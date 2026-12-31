/**
 * @file mib2.c
 * @brief 管理信息库 II（RFC1213）对象与访问函数
 *
 * 定义 MIB-II 各组的节点树、统计计数器，以及供代理查询/设置的
 * get_object_def/get_value/set_test/set_value 回调。
 *
 * @note MIB-2 与私有 MIB 树的 OID 必须保持升序排列，否则 getnext 操作
 *       会得到错误的结果。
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

#include "lwip/ip.h"
#include "lwip/ip_frag.h"
#include "lwip/mem.h"
#include "lwip/netif.h"
#include "lwip/snmp.h"
#include "lwip/snmp_asn1.h"
#include "lwip/snmp_structs.h"
#include "lwip/sys.h"
#include "lwip/tcp_impl.h"
#include "lwip/udp.h"
#include "netif/etharp.h"

/**
 * IANA assigned enterprise ID for lwIP is 26381
 * @see http://www.iana.org/assignments/enterprise-numbers
 *
 * @note this enterprise ID is assigned to the lwIP project,
 * all object identifiers living under this ID are assigned
 * by the lwIP maintainers (contact Christiaan Simons)!
 * @note don't change this define, use snmp_set_sysobjid()
 *
 * If you need to create your own private MIB you'll need
 * to apply for your own enterprise ID with IANA:
 * http://www.iana.org/numbers.html
 */
#define SNMP_ENTERPRISE_ID 26381
#define SNMP_SYSOBJID_LEN  7
#define SNMP_SYSOBJID                                                                                                                                \
    {                                                                                                                                                \
        1, 3, 6, 1, 4, 1, SNMP_ENTERPRISE_ID                                                                                                         \
    }

#ifndef SNMP_SYSSERVICES
#define SNMP_SYSSERVICES ((1 << 6) | (1 << 3) | ((IP_FORWARD) << 2))
#endif

#ifndef SNMP_GET_SYSUPTIME
#define SNMP_GET_SYSUPTIME(sysuptime) (sysuptime = (sys_now() / 10))
#endif

static void system_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od);
static void system_get_value(struct obj_def *od, u16_t len, void *value);
static u8_t system_set_test(struct obj_def *od, u16_t len, void *value);
static void system_set_value(struct obj_def *od, u16_t len, void *value);
static void interfaces_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od);
static void interfaces_get_value(struct obj_def *od, u16_t len, void *value);
static void ifentry_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od);
static void ifentry_get_value(struct obj_def *od, u16_t len, void *value);
#if !SNMP_SAFE_REQUESTS
static u8_t ifentry_set_test(struct obj_def *od, u16_t len, void *value);
static void ifentry_set_value(struct obj_def *od, u16_t len, void *value);
#endif /* SNMP_SAFE_REQUESTS */
static void atentry_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od);
static void atentry_get_value(struct obj_def *od, u16_t len, void *value);
static void ip_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od);
static void ip_get_value(struct obj_def *od, u16_t len, void *value);
static u8_t ip_set_test(struct obj_def *od, u16_t len, void *value);
static void ip_addrentry_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od);
static void ip_addrentry_get_value(struct obj_def *od, u16_t len, void *value);
static void ip_rteentry_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od);
static void ip_rteentry_get_value(struct obj_def *od, u16_t len, void *value);
static void ip_ntomentry_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od);
static void ip_ntomentry_get_value(struct obj_def *od, u16_t len, void *value);
static void icmp_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od);
static void icmp_get_value(struct obj_def *od, u16_t len, void *value);
#if LWIP_TCP
static void tcp_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od);
static void tcp_get_value(struct obj_def *od, u16_t len, void *value);
#ifdef THIS_SEEMS_UNUSED
static void tcpconnentry_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od);
static void tcpconnentry_get_value(struct obj_def *od, u16_t len, void *value);
#endif
#endif
static void udp_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od);
static void udp_get_value(struct obj_def *od, u16_t len, void *value);
static void udpentry_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od);
static void udpentry_get_value(struct obj_def *od, u16_t len, void *value);
static void snmp_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od);
static void snmp_get_value(struct obj_def *od, u16_t len, void *value);
static u8_t snmp_set_test(struct obj_def *od, u16_t len, void *value);
static void snmp_set_value(struct obj_def *od, u16_t len, void *value);

/* snmp .1.3.6.1.2.1.11 */
const mib_scalar_node  snmp_scalar    = {&snmp_get_object_def, &snmp_get_value, &snmp_set_test, &snmp_set_value, MIB_NODE_SC, 0};
const s32_t            snmp_ids[28]   = {1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 24, 25, 26, 27, 28, 29, 30};
struct mib_node *const snmp_nodes[28] = {
    (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar,
    (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar,
    (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar,
    (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar,
    (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar,
    (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar,
    (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar, (struct mib_node *)&snmp_scalar};
const struct mib_array_node snmp = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 28, snmp_ids, snmp_nodes};

/* dot3 and EtherLike MIB not planned. (transmission .1.3.6.1.2.1.10) */
/* historical (some say hysterical). (cmot .1.3.6.1.2.1.9) */
/* lwIP has no EGP, thus may not implement it. (egp .1.3.6.1.2.1.8) */

/* udp .1.3.6.1.2.1.7 */
/** index root node for udpTable */
struct mib_list_rootnode udp_root = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_LR, 0, NULL, NULL, 0};
const s32_t            udpentry_ids[2]   = {1, 2};
struct mib_node *const udpentry_nodes[2] = {
    (struct mib_node *)&udp_root,
    (struct mib_node *)&udp_root,
};
const struct mib_array_node udpentry = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 2, udpentry_ids, udpentry_nodes};

s32_t                     udptable_id   = 1;
struct mib_node          *udptable_node = (struct mib_node *)&udpentry;
struct mib_ram_array_node udptable      = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_RA, 0, &udptable_id, &udptable_node};

const mib_scalar_node  udp_scalar   = {&udp_get_object_def, &udp_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_SC, 0};
const s32_t            udp_ids[5]   = {1, 2, 3, 4, 5};
struct mib_node *const udp_nodes[5] = {
    (struct mib_node *)&udp_scalar, (struct mib_node *)&udp_scalar, (struct mib_node *)&udp_scalar, (struct mib_node *)&udp_scalar,
    (struct mib_node *)&udptable};
const struct mib_array_node udp = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 5, udp_ids, udp_nodes};

/* tcp .1.3.6.1.2.1.6 */
#if LWIP_TCP
/* only if the TCP protocol is available may implement this group */
/** index root node for tcpConnTable */
struct mib_list_rootnode tcpconntree_root = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_LR, 0, NULL, NULL, 0};
const s32_t            tcpconnentry_ids[5]   = {1, 2, 3, 4, 5};
struct mib_node *const tcpconnentry_nodes[5] = {
    (struct mib_node *)&tcpconntree_root, (struct mib_node *)&tcpconntree_root, (struct mib_node *)&tcpconntree_root,
    (struct mib_node *)&tcpconntree_root, (struct mib_node *)&tcpconntree_root};
const struct mib_array_node tcpconnentry    = {&noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 5,
                                               tcpconnentry_ids,        tcpconnentry_nodes};

s32_t                     tcpconntable_id   = 1;
struct mib_node          *tcpconntable_node = (struct mib_node *)&tcpconnentry;
struct mib_ram_array_node tcpconntable      = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_RA,
    /** @todo update maxlength when inserting / deleting from table
       0 when table is empty, 1 when more than one entry */
    0, &tcpconntable_id, &tcpconntable_node};

const mib_scalar_node       tcp_scalar    = {&tcp_get_object_def, &tcp_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_SC, 0};
const s32_t                 tcp_ids[15]   = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
struct mib_node *const      tcp_nodes[15] = {(struct mib_node *)&tcp_scalar,   (struct mib_node *)&tcp_scalar, (struct mib_node *)&tcp_scalar,
                                             (struct mib_node *)&tcp_scalar,   (struct mib_node *)&tcp_scalar, (struct mib_node *)&tcp_scalar,
                                             (struct mib_node *)&tcp_scalar,   (struct mib_node *)&tcp_scalar, (struct mib_node *)&tcp_scalar,
                                             (struct mib_node *)&tcp_scalar,   (struct mib_node *)&tcp_scalar, (struct mib_node *)&tcp_scalar,
                                             (struct mib_node *)&tcpconntable, (struct mib_node *)&tcp_scalar, (struct mib_node *)&tcp_scalar};
const struct mib_array_node tcp           = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 15, tcp_ids, tcp_nodes};
#endif

/* icmp .1.3.6.1.2.1.5 */
const mib_scalar_node  icmp_scalar    = {&icmp_get_object_def, &icmp_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_SC, 0};
const s32_t            icmp_ids[26]   = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26};
struct mib_node *const icmp_nodes[26] = {
    (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar,
    (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar,
    (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar,
    (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar,
    (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar,
    (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar,
    (struct mib_node *)&icmp_scalar, (struct mib_node *)&icmp_scalar};
const struct mib_array_node icmp = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 26, icmp_ids, icmp_nodes};

/** index root node for ipNetToMediaTable */
struct mib_list_rootnode ipntomtree_root = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_LR, 0, NULL, NULL, 0};
const s32_t            ipntomentry_ids[4]   = {1, 2, 3, 4};
struct mib_node *const ipntomentry_nodes[4] = {
    (struct mib_node *)&ipntomtree_root, (struct mib_node *)&ipntomtree_root, (struct mib_node *)&ipntomtree_root,
    (struct mib_node *)&ipntomtree_root};
const struct mib_array_node ipntomentry    = {&noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 4,
                                              ipntomentry_ids,         ipntomentry_nodes};

s32_t                     ipntomtable_id   = 1;
struct mib_node          *ipntomtable_node = (struct mib_node *)&ipntomentry;
struct mib_ram_array_node ipntomtable      = {&noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_RA, 0,
                                              &ipntomtable_id,         &ipntomtable_node};

/** index root node for ipRouteTable */
struct mib_list_rootnode iprtetree_root    = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_LR, 0, NULL, NULL, 0};
const s32_t            iprteentry_ids[13]   = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};
struct mib_node *const iprteentry_nodes[13] = {
    (struct mib_node *)&iprtetree_root, (struct mib_node *)&iprtetree_root, (struct mib_node *)&iprtetree_root, (struct mib_node *)&iprtetree_root,
    (struct mib_node *)&iprtetree_root, (struct mib_node *)&iprtetree_root, (struct mib_node *)&iprtetree_root, (struct mib_node *)&iprtetree_root,
    (struct mib_node *)&iprtetree_root, (struct mib_node *)&iprtetree_root, (struct mib_node *)&iprtetree_root, (struct mib_node *)&iprtetree_root,
    (struct mib_node *)&iprtetree_root};
const struct mib_array_node iprteentry    = {&noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 13,
                                             iprteentry_ids,          iprteentry_nodes};

s32_t                     iprtetable_id   = 1;
struct mib_node          *iprtetable_node = (struct mib_node *)&iprteentry;
struct mib_ram_array_node iprtetable      = {&noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_RA, 0,
                                             &iprtetable_id,          &iprtetable_node};

/** index root node for ipAddrTable */
struct mib_list_rootnode ipaddrtree_root  = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_LR, 0, NULL, NULL, 0};
const s32_t            ipaddrentry_ids[5]   = {1, 2, 3, 4, 5};
struct mib_node *const ipaddrentry_nodes[5] = {
    (struct mib_node *)&ipaddrtree_root, (struct mib_node *)&ipaddrtree_root, (struct mib_node *)&ipaddrtree_root,
    (struct mib_node *)&ipaddrtree_root, (struct mib_node *)&ipaddrtree_root};
const struct mib_array_node ipaddrentry    = {&noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 5,
                                              ipaddrentry_ids,         ipaddrentry_nodes};

s32_t                     ipaddrtable_id   = 1;
struct mib_node          *ipaddrtable_node = (struct mib_node *)&ipaddrentry;
struct mib_ram_array_node ipaddrtable      = {&noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_RA, 0,
                                              &ipaddrtable_id,         &ipaddrtable_node};

/* ip .1.3.6.1.2.1.4 */
const mib_scalar_node  ip_scalar           = {&ip_get_object_def, &ip_get_value, &ip_set_test, &noleafs_set_value, MIB_NODE_SC, 0};
const s32_t            ip_ids[23]          = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23};
struct mib_node *const ip_nodes[23]        = {
    (struct mib_node *)&ip_scalar,  (struct mib_node *)&ip_scalar,   (struct mib_node *)&ip_scalar, (struct mib_node *)&ip_scalar,
    (struct mib_node *)&ip_scalar,  (struct mib_node *)&ip_scalar,   (struct mib_node *)&ip_scalar, (struct mib_node *)&ip_scalar,
    (struct mib_node *)&ip_scalar,  (struct mib_node *)&ip_scalar,   (struct mib_node *)&ip_scalar, (struct mib_node *)&ip_scalar,
    (struct mib_node *)&ip_scalar,  (struct mib_node *)&ip_scalar,   (struct mib_node *)&ip_scalar, (struct mib_node *)&ip_scalar,
    (struct mib_node *)&ip_scalar,  (struct mib_node *)&ip_scalar,   (struct mib_node *)&ip_scalar, (struct mib_node *)&ipaddrtable,
    (struct mib_node *)&iprtetable, (struct mib_node *)&ipntomtable, (struct mib_node *)&ip_scalar};
const struct mib_array_node mib2_ip = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 23, ip_ids, ip_nodes};

/** index root node for atTable */
struct mib_list_rootnode arptree_root = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_LR, 0, NULL, NULL, 0};
const s32_t                 atentry_ids[3]   = {1, 2, 3};
struct mib_node *const      atentry_nodes[3] = {(struct mib_node *)&arptree_root, (struct mib_node *)&arptree_root, (struct mib_node *)&arptree_root};
const struct mib_array_node atentry          = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 3, atentry_ids, atentry_nodes};

const s32_t                 attable_id   = 1;
struct mib_node *const      attable_node = (struct mib_node *)&atentry;
const struct mib_array_node attable      = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 1, &attable_id, &attable_node};

/* at .1.3.6.1.2.1.3 */
s32_t                     at_id        = 1;
struct mib_node          *mib2_at_node = (struct mib_node *)&attable;
struct mib_ram_array_node at           = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_RA, 0, &at_id, &mib2_at_node};

/** index root node for ifTable */
struct mib_list_rootnode iflist_root = {
    &ifentry_get_object_def,
    &ifentry_get_value,
#if SNMP_SAFE_REQUESTS
    &noleafs_set_test,
    &noleafs_set_value,
#else  /* SNMP_SAFE_REQUESTS */
    &ifentry_set_test,
    &ifentry_set_value,
#endif /* SNMP_SAFE_REQUESTS */
    MIB_NODE_LR,
    0,
    NULL,
    NULL,
    0};
const s32_t            ifentry_ids[22]   = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22};
struct mib_node *const ifentry_nodes[22] = {
    (struct mib_node *)&iflist_root, (struct mib_node *)&iflist_root, (struct mib_node *)&iflist_root, (struct mib_node *)&iflist_root,
    (struct mib_node *)&iflist_root, (struct mib_node *)&iflist_root, (struct mib_node *)&iflist_root, (struct mib_node *)&iflist_root,
    (struct mib_node *)&iflist_root, (struct mib_node *)&iflist_root, (struct mib_node *)&iflist_root, (struct mib_node *)&iflist_root,
    (struct mib_node *)&iflist_root, (struct mib_node *)&iflist_root, (struct mib_node *)&iflist_root, (struct mib_node *)&iflist_root,
    (struct mib_node *)&iflist_root, (struct mib_node *)&iflist_root, (struct mib_node *)&iflist_root, (struct mib_node *)&iflist_root,
    (struct mib_node *)&iflist_root, (struct mib_node *)&iflist_root};
const struct mib_array_node ifentry = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 22, ifentry_ids, ifentry_nodes};

s32_t                     iftable_id   = 1;
struct mib_node          *iftable_node = (struct mib_node *)&ifentry;
struct mib_ram_array_node iftable      = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_RA, 0, &iftable_id, &iftable_node};

/* interfaces .1.3.6.1.2.1.2 */
const mib_scalar_node  interfaces_scalar = {&interfaces_get_object_def, &interfaces_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_SC, 0};
const s32_t            interfaces_ids[2] = {1, 2};
struct mib_node *const interfaces_nodes[2] = {(struct mib_node *)&interfaces_scalar, (struct mib_node *)&iftable};
const struct mib_array_node interfaces     = {&noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 2,
                                              interfaces_ids,          interfaces_nodes};

/*             0 1 2 3 4 5 6 */
/* system .1.3.6.1.2.1.1 */
const mib_scalar_node  sys_tem_scalar      = {&system_get_object_def, &system_get_value, &system_set_test, &system_set_value, MIB_NODE_SC, 0};
const s32_t            sys_tem_ids[7]      = {1, 2, 3, 4, 5, 6, 7};
struct mib_node *const sys_tem_nodes[7] = {(struct mib_node *)&sys_tem_scalar, (struct mib_node *)&sys_tem_scalar, (struct mib_node *)&sys_tem_scalar,
                                           (struct mib_node *)&sys_tem_scalar, (struct mib_node *)&sys_tem_scalar, (struct mib_node *)&sys_tem_scalar,
                                           (struct mib_node *)&sys_tem_scalar};
/* work around name issue with 'sys_tem', some compiler(s?) seem to reserve 'system' */
const struct mib_array_node sys_tem     = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 7, sys_tem_ids, sys_tem_nodes};

/* mib-2 .1.3.6.1.2.1 */
#if LWIP_TCP
#define MIB2_GROUPS 8
#else
#define MIB2_GROUPS 7
#endif
const s32_t mib2_ids[MIB2_GROUPS] = {1, 2, 3, 4, 5,
#if LWIP_TCP
                                     6,
#endif
                                     7, 11};
struct mib_node *const mib2_nodes[MIB2_GROUPS] = {(struct mib_node *)&sys_tem, (struct mib_node *)&interfaces, (struct mib_node *)&at,
                                                  (struct mib_node *)&mib2_ip, (struct mib_node *)&icmp,
#if LWIP_TCP
                                                  (struct mib_node *)&tcp,
#endif
                                                  (struct mib_node *)&udp,     (struct mib_node *)&snmp};

const struct mib_array_node mib2 = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, MIB2_GROUPS, mib2_ids, mib2_nodes};

/* mgmt .1.3.6.1.2 */
const s32_t                 mgmt_ids[1]   = {1};
struct mib_node *const      mgmt_nodes[1] = {(struct mib_node *)&mib2};
const struct mib_array_node mgmt          = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 1, mgmt_ids, mgmt_nodes};

/* internet .1.3.6.1 */
#if SNMP_PRIVATE_MIB
/* When using a private MIB, you have to create a file 'private_mib.h' that contains
 * a 'struct mib_array_node mib_private' which contains your MIB. */
s32_t                       internet_ids[2]   = {2, 4};
struct mib_node *const      internet_nodes[2] = {(struct mib_node *)&mgmt, (struct mib_node *)&mib_private};
const struct mib_array_node internet          = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 2, internet_ids, internet_nodes};
#else
const s32_t                 internet_ids[1]   = {2};
struct mib_node *const      internet_nodes[1] = {(struct mib_node *)&mgmt};
const struct mib_array_node internet          = {
    &noleafs_get_object_def, &noleafs_get_value, &noleafs_set_test, &noleafs_set_value, MIB_NODE_AR, 1, internet_ids, internet_nodes};
#endif

/** mib-2.system.sysObjectID  */
static struct snmp_obj_id sysobjid   = {SNMP_SYSOBJID_LEN, SNMP_SYSOBJID};
/** enterprise ID for generic TRAPs, .iso.org.dod.internet.mgmt.mib-2.snmp */
static struct snmp_obj_id snmpgrp_id = {
    7, {1, 3, 6, 1, 2, 1, 11}
};
/** mib-2.system.sysServices */
static const s32_t sysservices                  = SNMP_SYSSERVICES;

/** mib-2.system.sysDescr */
static const u8_t sysdescr_len_default          = 4;
static const u8_t sysdescr_default[]            = "lwIP";
static u8_t      *sysdescr_len_ptr              = (u8_t *)&sysdescr_len_default;
static u8_t      *sysdescr_ptr                  = (u8_t *)&sysdescr_default[0];
/** mib-2.system.sysContact */
static const u8_t syscontact_len_default        = 0;
static const u8_t syscontact_default[]          = "";
static u8_t      *syscontact_len_ptr            = (u8_t *)&syscontact_len_default;
static u8_t      *syscontact_ptr                = (u8_t *)&syscontact_default[0];
/** mib-2.system.sysName */
static const u8_t sysname_len_default           = 8;
static const u8_t sysname_default[]             = "FQDN-unk";
static u8_t      *sysname_len_ptr               = (u8_t *)&sysname_len_default;
static u8_t      *sysname_ptr                   = (u8_t *)&sysname_default[0];
/** mib-2.system.sysLocation */
static const u8_t syslocation_len_default       = 0;
static const u8_t syslocation_default[]         = "";
static u8_t      *syslocation_len_ptr           = (u8_t *)&syslocation_len_default;
static u8_t      *syslocation_ptr               = (u8_t *)&syslocation_default[0];
/** mib-2.snmp.snmpEnableAuthenTraps */
static const u8_t snmpenableauthentraps_default = 2; /* disabled */
static u8_t      *snmpenableauthentraps_ptr     = (u8_t *)&snmpenableauthentraps_default;

/** mib-2.interfaces.ifTable.ifEntry.ifSpecific (zeroDotZero) */
static const struct snmp_obj_id ifspecific      = {
    2, {0, 0}
};
/** mib-2.ip.ipRouteTable.ipRouteEntry.ipRouteInfo (zeroDotZero) */
static const struct snmp_obj_id iprouteinfo = {
    2, {0, 0}
};

/* mib-2.system counter(s) */
static u32_t sysuptime    = 0;

/* mib-2.ip counter(s) */
static u32_t ipinreceives = 0, ipinhdrerrors = 0, ipinaddrerrors = 0, ipforwdatagrams = 0, ipinunknownprotos = 0, ipindiscards = 0, ipindelivers = 0,
             ipoutrequests = 0, ipoutdiscards = 0, ipoutnoroutes = 0, ipreasmreqds = 0, ipreasmoks = 0, ipreasmfails = 0, ipfragoks = 0,
             ipfragfails = 0, ipfragcreates = 0, iproutingdiscards = 0;
/* mib-2.icmp counter(s) */
static u32_t icmpinmsgs = 0, icmpinerrors = 0, icmpindestunreachs = 0, icmpintimeexcds = 0, icmpinparmprobs = 0, icmpinsrcquenchs = 0,
             icmpinredirects = 0, icmpinechos = 0, icmpinechoreps = 0, icmpintimestamps = 0, icmpintimestampreps = 0, icmpinaddrmasks = 0,
             icmpinaddrmaskreps = 0, icmpoutmsgs = 0, icmpouterrors = 0, icmpoutdestunreachs = 0, icmpouttimeexcds = 0, icmpoutparmprobs = 0,
             icmpoutsrcquenchs = 0, icmpoutredirects = 0, icmpoutechos = 0, icmpoutechoreps = 0, icmpouttimestamps = 0, icmpouttimestampreps = 0,
             icmpoutaddrmasks = 0, icmpoutaddrmaskreps = 0;
/* mib-2.tcp counter(s) */
static u32_t tcpactiveopens = 0, tcppassiveopens = 0, tcpattemptfails = 0, tcpestabresets = 0, tcpinsegs = 0, tcpoutsegs = 0, tcpretranssegs = 0,
             tcpinerrs = 0, tcpoutrsts = 0;
/* mib-2.udp counter(s) */
static u32_t udpindatagrams = 0, udpnoports = 0, udpinerrors = 0, udpoutdatagrams = 0;
/* mib-2.snmp counter(s) */
static u32_t snmpinpkts = 0, snmpoutpkts = 0, snmpinbadversions = 0, snmpinbadcommunitynames = 0, snmpinbadcommunityuses = 0, snmpinasnparseerrs = 0,
             snmpintoobigs = 0, snmpinnosuchnames = 0, snmpinbadvalues = 0, snmpinreadonlys = 0, snmpingenerrs = 0, snmpintotalreqvars = 0,
             snmpintotalsetvars = 0, snmpingetrequests = 0, snmpingetnexts = 0, snmpinsetrequests = 0, snmpingetresponses = 0, snmpintraps = 0,
             snmpouttoobigs = 0, snmpoutnosuchnames = 0, snmpoutbadvalues = 0, snmpoutgenerrs = 0, snmpoutgetrequests = 0, snmpoutgetnexts = 0,
             snmpoutsetrequests = 0, snmpoutgetresponses = 0, snmpouttraps = 0;

/* prototypes of the following functions are in lwip/src/include/lwip/snmp.h */
/**
 * @brief 拷贝八位组串的 n 个字节
 *
 * @details 只做定长字节复制，不追加结束符，也不检查目标缓冲区大小，
 *          调用者需保证 dst 至少有 n 字节空间。
 *
 * @param[out] dst 目标缓冲区
 * @param[in]  src 源字符串
 * @param[in]  n   要拷贝的字节数
 */
static void ocstrncpy(u8_t *dst, u8_t *src, u16_t n)
{
    u16_t i = n;

    while (i > 0) {
        i--;
        *dst++ = *src++;
    }
}

/**
 * @brief 拷贝对象标识符的 n 个子标识
 *
 * @details 以 s32_t 为单位逐项复制，不做长度检查，调用者需保证 dst 可容纳
 *          n 个元素。
 *
 * @param[out] dst 目标子标识数组
 * @param[in]  src 源子标识数组
 * @param[in]  n   要拷贝的子标识个数
 */
void objectidncpy(s32_t *dst, s32_t *src, u8_t n)
{
    u8_t i = n;

    while (i > 0) {
        i--;
        *dst++ = *src++;
    }
}

/**
 * @brief 设置 sysDescr 的字符串指针与长度指针
 *
 * @details 指向 mib-2.system.sysDescr(.1.3.6.1.2.1.1.1) 的实际存储，通常位于
 *          lwIP 之外的非易失内存；str 为 NULL 时保持默认值 "lwIP" 不变。
 *          函数名沿用原实现的拼写 sysdesr。
 *
 * @param[in] str 新的字符串地址，NULL 表示不修改
 * @param[in] len 指向字符串长度的指针（不含结束符），str 非 NULL 时必须有效
 */
void snmp_set_sysdesr(u8_t *str, u8_t *len)
{
    if (str != NULL) {
        sysdescr_ptr     = str;
        sysdescr_len_ptr = len;
    }
}

/**
 * @brief 取出内部 sysObjectID 的地址
 *
 * @details 返回的是文件内静态对象 sysobjid 的指针，即
 *          mib-2.system.sysObjectID(.1.3.6.1.2.1.1.2) 的当前取值。
 *
 * @param[out] oid 返回指向 sysObjectID 的指针
 */
void snmp_get_sysobjid_ptr(struct snmp_obj_id **oid)
{
    *oid = &sysobjid;
}

/**
 * @brief 覆盖 sysObjectID 的取值
 *
 * @details 用调用者给出的对象标识符整体替换内部 sysobjid（含长度和子标识
 *          数组），一般用于把 sysObjectID 设置为厂商自己的企业 OID。
 *
 * @param[in] oid 新的对象标识符
 */
void snmp_set_sysobjid(struct snmp_obj_id *oid)
{
    sysobjid = *oid;
}

/**
 * @brief 把 sysUpTime 递增一个计时单位
 *
 * @details sysUpTime 以 10ms 为单位，调用者需按 10ms 周期调用本函数（可在
 *          定时器中断或信号处理中调用）；取值时 snmp_get_sysuptime() 会先用
 *          SNMP_GET_SYSUPTIME 宏刷新该值。
 */
void snmp_inc_sysuptime(void)
{
    sysuptime++;
}

/**
 * @brief 按给定增量累加 sysUpTime
 *
 * @details 适用于一次性补上若干计时单位的场景，value 的单位同样是 10ms。
 *
 * @param[in] value 要累加的 10ms 计时单位数
 */
void snmp_add_sysuptime(u32_t value)
{
    sysuptime += value;
}

/**
 * @brief 读取 sysUpTime 的当前值
 *
 * @details 先执行 SNMP_GET_SYSUPTIME 宏刷新内部计数（默认取 sys_now()/10，
 *          即毫秒转 10ms 单位），再把结果写入 *value。
 *
 * @param[out] value 返回 sysUpTime（10ms 单位，对应 TimeTicks）
 */
void snmp_get_sysuptime(u32_t *value)
{
    SNMP_GET_SYSUPTIME(sysuptime);
    *value = sysuptime;
}

/**
 * @brief 设置 sysContact 的字符串指针与长度指针
 *
 * @details 指向 mib-2.system.sysContact(.1.3.6.1.2.1.1.4) 的实际存储，便于把
 *          该可写对象重定向到非易失内存；ocstr 为 NULL 时保持默认空串，
 *          此时该对象仍为只读（set_test 会拒绝写入）。
 *
 * @param[in] ocstr    新的字符串地址，NULL 表示不修改
 * @param[in] ocstrlen 指向字符串长度的指针（不含结束符）
 */
void snmp_set_syscontact(u8_t *ocstr, u8_t *ocstrlen)
{
    if (ocstr != NULL) {
        syscontact_ptr     = ocstr;
        syscontact_len_ptr = ocstrlen;
    }
}

/**
 * @brief 设置 sysName 的字符串指针与长度指针
 *
 * @details 对应 mib-2.system.sysName(.1.3.6.1.2.1.1.5)，默认值为 "FQDN-unk"；
 *          ocstr 为 NULL 时保持默认缓冲区，此时该对象不可写。
 *
 * @param[in] ocstr    新的字符串地址，NULL 表示不修改
 * @param[in] ocstrlen 指向字符串长度的指针（不含结束符）
 */
void snmp_set_sysname(u8_t *ocstr, u8_t *ocstrlen)
{
    if (ocstr != NULL) {
        sysname_ptr     = ocstr;
        sysname_len_ptr = ocstrlen;
    }
}

/**
 * @brief 设置 sysLocation 的字符串指针与长度指针
 *
 * @details 对应 mib-2.system.sysLocation(.1.3.6.1.2.1.1.6)，默认值为空串；
 *          ocstr 为 NULL 时保持默认缓冲区，此时该对象不可写。
 *
 * @param[in] ocstr    新的字符串地址，NULL 表示不修改
 * @param[in] ocstrlen 指向字符串长度的指针（不含结束符）
 */
void snmp_set_syslocation(u8_t *ocstr, u8_t *ocstrlen)
{
    if (ocstr != NULL) {
        syslocation_ptr     = ocstr;
        syslocation_len_ptr = ocstrlen;
    }
}

/**
 * @brief 累加接口的 ifInOctets 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.2.2.1.10，把接收字节数累加到
 *          netif->ifinoctets，由 ifentry_get_value() 读出。
 *
 * @param[in,out] ni    目标网络接口
 * @param[in]     value 本次新增的字节数
 */
void snmp_add_ifinoctets(struct netif *ni, u32_t value)
{
    ni->ifinoctets += value;
}

/**
 * @brief 递增接口的 ifInUcastPkts 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.2.2.1.11，累加 netif->ifinucastpkts，
 *          统计收到的单播报文数。
 *
 * @param[in,out] ni 目标网络接口
 */
void snmp_inc_ifinucastpkts(struct netif *ni)
{
    (ni->ifinucastpkts)++;
}

/**
 * @brief 递增接口的 ifInNUcastPkts 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.2.2.1.12，累加 netif->ifinnucastpkts，
 *          统计收到的非单播（广播/多播）报文数。
 *
 * @param[in,out] ni 目标网络接口
 */
void snmp_inc_ifinnucastpkts(struct netif *ni)
{
    (ni->ifinnucastpkts)++;
}

/**
 * @brief 递增接口的 ifInDiscards 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.2.2.1.13，累加 netif->ifindiscards，
 *          统计因资源不足等原因被丢弃的入方向报文。
 *
 * @param[in,out] ni 目标网络接口
 */
void snmp_inc_ifindiscards(struct netif *ni)
{
    (ni->ifindiscards)++;
}

/**
 * @brief 累加接口的 ifOutOctets 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.2.2.1.16，把发送字节数累加到
 *          netif->ifoutoctets，由 ifentry_get_value() 读出。
 *
 * @param[in,out] ni    目标网络接口
 * @param[in]     value 本次新增的字节数
 */
void snmp_add_ifoutoctets(struct netif *ni, u32_t value)
{
    ni->ifoutoctets += value;
}

/**
 * @brief 递增接口的 ifOutUcastPkts 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.2.2.1.17，累加 netif->ifoutucastpkts，
 *          统计发出的单播报文数。
 *
 * @param[in,out] ni 目标网络接口
 */
void snmp_inc_ifoutucastpkts(struct netif *ni)
{
    (ni->ifoutucastpkts)++;
}

/**
 * @brief 递增接口的 ifOutNUcastPkts 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.2.2.1.18，累加 netif->ifoutnucastpkts，
 *          统计发出的非单播（广播/多播）报文数。
 *
 * @param[in,out] ni 目标网络接口
 */
void snmp_inc_ifoutnucastpkts(struct netif *ni)
{
    (ni->ifoutnucastpkts)++;
}

/**
 * @brief 递增接口的 ifOutDiscards 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.2.2.1.19，累加 netif->ifoutdiscards，
 *          统计因资源不足等原因被丢弃的出方向报文。
 *
 * @param[in,out] ni 目标网络接口
 */
void snmp_inc_ifoutdiscards(struct netif *ni)
{
    (ni->ifoutdiscards)++;
}

/**
 * @brief 把新接口追加到 ifTable 的索引链表
 *
 * @details 以 iflist_root.count+1 作为新的 ifIndex 调用 snmp_mib_node_insert()，
 *          插入成功后把 iftable.maxlength 置 1，使 ifTable 可以被 getnext
 *          遍历。该函数通常由 netif_add() 调用。
 */
void snmp_inc_iflist(void)
{
    struct mib_list_node *if_node = NULL;

    snmp_mib_node_insert(&iflist_root, iflist_root.count + 1, &if_node);
    /* enable getnext traversal on filled table */
    iftable.maxlength = 1;
}

/**
 * @brief 从 ifTable 的索引链表中删除最后一个接口
 *
 * @details 删除 iflist_root 的尾节点；当链表清空时把 iftable.maxlength 置 0，
 *          避免 getnext 继续遍历空表。该函数通常由 netif_remove() 调用。
 */
void snmp_dec_iflist(void)
{
    snmp_mib_node_delete(&iflist_root, iflist_root.tail);

    /* disable getnext traversal on empty table */
    if (iflist_root.count == 0) {
        iftable.maxlength = 0;
    }
}

/**
 * @brief 把 ARP 表项索引插入 atTable 与 ipNetToMediaTable 的索引树
 *
 * @details 索引由 5 段组成：ifIndex 加上 IPv4 地址的 4 个字节。函数对
 *          arptree_root（.1.3.6.1.2.1.3）和 ipntomtree_root（.1.3.6.1.2.1.4.22）
 *          两棵树分别执行插入，缺失的中间层通过 snmp_mib_lrn_alloc() 分配
 *          链表根节点；当插到第 4 级节点时挂上 atentry_get_object_def/
 *          atentry_get_value 或 ip_ntomentry_get_object_def/ip_ntomentry_get_value
 *          回调，set 回调统一为 noleafs_*。最后把两张表的 maxlength 置 1。
 *
 * @param[in] ni 表项所属的网络接口
 * @param[in] ip 表项对应的 IPv4 地址
 */
void snmp_insert_arpidx_tree(struct netif *ni, ip_addr_t *ip)
{
    struct mib_list_rootnode *at_rn;
    struct mib_list_node     *at_node;
    s32_t                     arpidx[5];
    u8_t                      level, tree;

    LWIP_ASSERT("ni != NULL", ni != NULL);
    snmp_netiftoifindex(ni, &arpidx[0]);
    snmp_iptooid(ip, &arpidx[1]);

    for (tree = 0; tree < 2; tree++) {
        if (tree == 0) {
            at_rn = &arptree_root;
        } else {
            at_rn = &ipntomtree_root;
        }

        for (level = 0; level < 5; level++) {
            at_node = NULL;
            snmp_mib_node_insert(at_rn, arpidx[level], &at_node);

            if ((level != 4) && (at_node != NULL)) {
                if (at_node->nptr == NULL) {
                    at_rn         = snmp_mib_lrn_alloc();
                    at_node->nptr = (struct mib_node *)at_rn;

                    if (at_rn != NULL) {
                        if (level == 3) {
                            if (tree == 0) {
                                at_rn->get_object_def = atentry_get_object_def;
                                at_rn->get_value      = atentry_get_value;
                            } else {
                                at_rn->get_object_def = ip_ntomentry_get_object_def;
                                at_rn->get_value      = ip_ntomentry_get_value;
                            }

                            at_rn->set_test  = noleafs_set_test;
                            at_rn->set_value = noleafs_set_value;
                        }
                    } else {
                        /* at_rn == NULL, malloc failure */
                        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("snmp_insert_arpidx_tree() insert failed, mem full"));
                        break;
                    }
                } else {
                    at_rn = (struct mib_list_rootnode *)at_node->nptr;
                }
            }
        }
    }

    /* enable getnext traversal on filled tables */
    at.maxlength          = 1;
    ipntomtable.maxlength = 1;
}

/**
 * @brief 从 atTable 与 ipNetToMediaTable 的索引树中删除 ARP 表项索引
 *
 * @details 对两棵索引树分别自顶向下查找，把可删除的节点记录到 del_rn/del_n：
 *          命中多个子节点的层（fc==2）会取消此前的删除标记，命中的子标识
 *          不存在（fc==0）则放弃该树。标记完成后逆序删除节点，并释放因此
 *          变成孤儿的子链表根节点。最后在表为空时把 maxlength 置 0。
 *
 * @param[in] ni 表项所属的网络接口
 * @param[in] ip 表项对应的 IPv4 地址
 */
void snmp_delete_arpidx_tree(struct netif *ni, ip_addr_t *ip)
{
    struct mib_list_rootnode *at_rn, *next, *del_rn[5];
    struct mib_list_node     *at_n, *del_n[5];
    s32_t                     arpidx[5];
    u8_t                      fc, tree, level, del_cnt;

    snmp_netiftoifindex(ni, &arpidx[0]);
    snmp_iptooid(ip, &arpidx[1]);

    for (tree = 0; tree < 2; tree++) {
        /* mark nodes for deletion */
        if (tree == 0) {
            at_rn = &arptree_root;
        } else {
            at_rn = &ipntomtree_root;
        }

        level   = 0;
        del_cnt = 0;

        while ((level < 5) && (at_rn != NULL)) {
            fc = snmp_mib_node_find(at_rn, arpidx[level], &at_n);

            if (fc == 0) {
                /* arpidx[level] does not exist */
                del_cnt = 0;
                at_rn   = NULL;
            } else if (fc == 1) {
                del_rn[del_cnt] = at_rn;
                del_n[del_cnt]  = at_n;
                del_cnt++;
                at_rn = (struct mib_list_rootnode *)(at_n->nptr);
            } else if (fc == 2) {
                /* reset delete (2 or more childs) */
                del_cnt = 0;
                at_rn   = (struct mib_list_rootnode *)(at_n->nptr);
            }

            level++;
        }

        /* delete marked index nodes */
        while (del_cnt > 0) {
            del_cnt--;

            at_rn = del_rn[del_cnt];
            at_n  = del_n[del_cnt];

            next  = snmp_mib_node_delete(at_rn, at_n);

            if (next != NULL) {
                LWIP_ASSERT("next_count == 0", next->count == 0);
                snmp_mib_lrn_free(next);
            }
        }
    }

    /* disable getnext traversal on empty tables */
    if (arptree_root.count == 0) {
        at.maxlength = 0;
    }

    if (ipntomtree_root.count == 0) {
        ipntomtable.maxlength = 0;
    }
}

/**
 * @brief 递增 MIB-II ipInReceives 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.3，累计 IP 层收到的数据报总数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_ipinreceives(void)
{
    ipinreceives++;
}

/**
 * @brief 递增 MIB-II ipInHdrErrors 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.4，累计首部错误（校验和、版本、长度等）而丢弃的数据报数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_ipinhdrerrors(void)
{
    ipinhdrerrors++;
}

/**
 * @brief 递增 MIB-II ipInAddrErrors 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.5，累计因目的地址非法而丢弃的数据报数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_ipinaddrerrors(void)
{
    ipinaddrerrors++;
}

/**
 * @brief 递增 MIB-II ipForwDatagrams 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.6，累计成功转发的数据报数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_ipforwdatagrams(void)
{
    ipforwdatagrams++;
}

/**
 * @brief 递增 MIB-II ipInUnknownProtos 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.7，累计因上层协议未知而丢弃的数据报数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_ipinunknownprotos(void)
{
    ipinunknownprotos++;
}

/**
 * @brief 递增 MIB-II ipInDiscards 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.8，累计因资源不足等原因丢弃的入方向数据报数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_ipindiscards(void)
{
    ipindiscards++;
}

/**
 * @brief 递增 MIB-II ipInDelivers 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.9，累计成功递交给上层协议的数据报数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_ipindelivers(void)
{
    ipindelivers++;
}

/**
 * @brief 递增 MIB-II ipOutRequests 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.10，累计本机 IP 层收到的发送请求数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_ipoutrequests(void)
{
    ipoutrequests++;
}

/**
 * @brief 递增 MIB-II ipOutDiscards 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.11，累计因资源不足等原因丢弃的出方向数据报数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_ipoutdiscards(void)
{
    ipoutdiscards++;
}

/**
 * @brief 递增 MIB-II ipOutNoRoutes 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.12，累计因找不到路由而丢弃的出方向数据报数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_ipoutnoroutes(void)
{
    ipoutnoroutes++;
}

/**
 * @brief 递增 MIB-II ipReasmReqds 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.14，累计需要重组的 IP 分片数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_ipreasmreqds(void)
{
    ipreasmreqds++;
}

/**
 * @brief 递增 MIB-II ipReasmOKs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.15，累计重组成功的数据报数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_ipreasmoks(void)
{
    ipreasmoks++;
}

/**
 * @brief 递增 MIB-II ipReasmFails 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.16，累计重组失败次数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_ipreasmfails(void)
{
    ipreasmfails++;
}

/**
 * @brief 递增 MIB-II ipFragOKs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.17，累计分片成功的数据报数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_ipfragoks(void)
{
    ipfragoks++;
}

/**
 * @brief 递增 MIB-II ipFragFails 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.18，累计需要分片但分片失败（如置位 DF）的数据报数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_ipfragfails(void)
{
    ipfragfails++;
}

/**
 * @brief 递增 MIB-II ipFragCreates 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.19，累计产生的 IP 分片数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_ipfragcreates(void)
{
    ipfragcreates++;
}

/**
 * @brief 递增 MIB-II ipRoutingDiscards 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.4.23，累计被丢弃的无效路由表项数；该计数值由 ip_get_value() 读出后装入响应。
 */
void snmp_inc_iproutingdiscards(void)
{
    iproutingdiscards++;
}

/**
 * @brief 把接口地址索引插入 ipAddrTable 的索引树
 *
 * @details 索引为接口 IPv4 地址的 4 个字节（.1.3.6.1.2.1.4.20）；逐级插入到
 *          ipaddrtree_root，缺失的中间层分配链表根节点，插到第 3 级节点时挂上
 *          ip_addrentry_get_object_def/ip_addrentry_get_value 回调，set 回调为
 *          noleafs_*。最后把 ipaddrtable.maxlength 置 1。
 *
 * @param[in] ni 提供 ip_addr 的网络接口
 */
void snmp_insert_ipaddridx_tree(struct netif *ni)
{
    struct mib_list_rootnode *ipa_rn;
    struct mib_list_node     *ipa_node;
    s32_t                     ipaddridx[4];
    u8_t                      level;

    LWIP_ASSERT("ni != NULL", ni != NULL);
    snmp_iptooid(&ni->ip_addr, &ipaddridx[0]);

    level  = 0;
    ipa_rn = &ipaddrtree_root;

    while (level < 4) {
        ipa_node = NULL;
        snmp_mib_node_insert(ipa_rn, ipaddridx[level], &ipa_node);

        if ((level != 3) && (ipa_node != NULL)) {
            if (ipa_node->nptr == NULL) {
                ipa_rn         = snmp_mib_lrn_alloc();
                ipa_node->nptr = (struct mib_node *)ipa_rn;

                if (ipa_rn != NULL) {
                    if (level == 2) {
                        ipa_rn->get_object_def = ip_addrentry_get_object_def;
                        ipa_rn->get_value      = ip_addrentry_get_value;
                        ipa_rn->set_test       = noleafs_set_test;
                        ipa_rn->set_value      = noleafs_set_value;
                    }
                } else {
                    /* ipa_rn == NULL, malloc failure */
                    LWIP_DEBUGF(SNMP_MIB_DEBUG, ("snmp_insert_ipaddridx_tree() insert failed, mem full"));
                    break;
                }
            } else {
                ipa_rn = (struct mib_list_rootnode *)ipa_node->nptr;
            }
        }

        level++;
    }

    /* enable getnext traversal on filled table */
    ipaddrtable.maxlength = 1;
}

/**
 * @brief 从 ipAddrTable 的索引树中删除接口地址索引
 *
 * @details 自顶向下按地址的 4 个字节查找并标记可删除节点；遇到仍有多个子节点
 *          的层时清空删除标记，遇到不存在的子标识则放弃。随后逆序删除已标记
 *          的节点并释放孤儿子树，表空时把 ipaddrtable.maxlength 置 0。
 *
 * @param[in] ni 提供 ip_addr 的网络接口
 */
void snmp_delete_ipaddridx_tree(struct netif *ni)
{
    struct mib_list_rootnode *ipa_rn, *next, *del_rn[4];
    struct mib_list_node     *ipa_n, *del_n[4];
    s32_t                     ipaddridx[4];
    u8_t                      fc, level, del_cnt;

    LWIP_ASSERT("ni != NULL", ni != NULL);
    snmp_iptooid(&ni->ip_addr, &ipaddridx[0]);

    /* mark nodes for deletion */
    level   = 0;
    del_cnt = 0;
    ipa_rn  = &ipaddrtree_root;

    while ((level < 4) && (ipa_rn != NULL)) {
        fc = snmp_mib_node_find(ipa_rn, ipaddridx[level], &ipa_n);

        if (fc == 0) {
            /* ipaddridx[level] does not exist */
            del_cnt = 0;
            ipa_rn  = NULL;
        } else if (fc == 1) {
            del_rn[del_cnt] = ipa_rn;
            del_n[del_cnt]  = ipa_n;
            del_cnt++;
            ipa_rn = (struct mib_list_rootnode *)(ipa_n->nptr);
        } else if (fc == 2) {
            /* reset delete (2 or more childs) */
            del_cnt = 0;
            ipa_rn  = (struct mib_list_rootnode *)(ipa_n->nptr);
        }

        level++;
    }

    /* delete marked index nodes */
    while (del_cnt > 0) {
        del_cnt--;

        ipa_rn = del_rn[del_cnt];
        ipa_n  = del_n[del_cnt];

        next   = snmp_mib_node_delete(ipa_rn, ipa_n);

        if (next != NULL) {
            LWIP_ASSERT("next_count == 0", next->count == 0);
            snmp_mib_lrn_free(next);
        }
    }

    /* disable getnext traversal on empty table */
    if (ipaddrtree_root.count == 0) {
        ipaddrtable.maxlength = 0;
    }
}

/**
 * @brief 把路由索引插入 ipRouteTable 的索引树
 *
 * @details dflt 非 0 时索引为目的地址 0.0.0.0（默认路由）；否则用接口地址与
 *          掩码相与得到网络地址，若结果为 0.0.0.0 则视为默认路由保留而不插入。
 *          索引为 4 个字节（.1.3.6.1.2.1.4.21），逐级插入 iprtetree_root，
 *          缺失的中间层分配链表根节点，第 3 级挂上
 *          ip_rteentry_get_object_def/ip_rteentry_get_value 回调；最后把
 *          iprtetable.maxlength 置 1。
 *
 * @param[in] dflt 非 0 表示默认路由，0 表示按接口网络地址生成的路由
 * @param[in] ni   该路由对应的网络接口
 */
void snmp_insert_iprteidx_tree(u8_t dflt, struct netif *ni)
{
    u8_t      insert = 0;
    ip_addr_t dst;

    if (dflt != 0) {
        /* the default route 0.0.0.0 */
        ip_addr_set_any(&dst);
        insert = 1;
    } else {
        /* route to the network address */
        ip_addr_get_network(&dst, &ni->ip_addr, &ni->netmask);

        /* exclude 0.0.0.0 network (reserved for default rte) */
        if (!ip_addr_isany(&dst)) {
            insert = 1;
        }
    }

    if (insert) {
        struct mib_list_rootnode *iprte_rn;
        struct mib_list_node     *iprte_node;
        s32_t                     iprteidx[4];
        u8_t                      level;

        snmp_iptooid(&dst, &iprteidx[0]);
        level    = 0;
        iprte_rn = &iprtetree_root;

        while (level < 4) {
            iprte_node = NULL;
            snmp_mib_node_insert(iprte_rn, iprteidx[level], &iprte_node);

            if ((level != 3) && (iprte_node != NULL)) {
                if (iprte_node->nptr == NULL) {
                    iprte_rn         = snmp_mib_lrn_alloc();
                    iprte_node->nptr = (struct mib_node *)iprte_rn;

                    if (iprte_rn != NULL) {
                        if (level == 2) {
                            iprte_rn->get_object_def = ip_rteentry_get_object_def;
                            iprte_rn->get_value      = ip_rteentry_get_value;
                            iprte_rn->set_test       = noleafs_set_test;
                            iprte_rn->set_value      = noleafs_set_value;
                        }
                    } else {
                        /* iprte_rn == NULL, malloc failure */
                        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("snmp_insert_iprteidx_tree() insert failed, mem full"));
                        break;
                    }
                } else {
                    iprte_rn = (struct mib_list_rootnode *)iprte_node->nptr;
                }
            }

            level++;
        }
    }

    /* enable getnext traversal on filled table */
    iprtetable.maxlength = 1;
}

/**
 * @brief 从 ipRouteTable 的索引树中删除路由索引
 *
 * @details 与插入时一致地计算目的地址（默认路由为 0.0.0.0，否则为接口网络
 *          地址，0.0.0.0 网络不处理），自顶向下查找并标记可删除节点，遇到
 *          多子节点层清空标记、遇到不存在的子标识则放弃；随后逆序删除并释放
 *          孤儿子树，表空时把 iprtetable.maxlength 置 0。
 *
 * @param[in] dflt 非 0 表示默认路由，0 表示按接口网络地址生成的路由
 * @param[in] ni   该路由对应的网络接口
 */
void snmp_delete_iprteidx_tree(u8_t dflt, struct netif *ni)
{
    u8_t      del = 0;
    ip_addr_t dst;

    if (dflt != 0) {
        /* the default route 0.0.0.0 */
        ip_addr_set_any(&dst);
        del = 1;
    } else {
        /* route to the network address */
        ip_addr_get_network(&dst, &ni->ip_addr, &ni->netmask);

        /* exclude 0.0.0.0 network (reserved for default rte) */
        if (!ip_addr_isany(&dst)) {
            del = 1;
        }
    }

    if (del) {
        struct mib_list_rootnode *iprte_rn, *next, *del_rn[4];
        struct mib_list_node     *iprte_n, *del_n[4];
        s32_t                     iprteidx[4];
        u8_t                      fc, level, del_cnt;

        snmp_iptooid(&dst, &iprteidx[0]);
        /* mark nodes for deletion */
        level    = 0;
        del_cnt  = 0;
        iprte_rn = &iprtetree_root;

        while ((level < 4) && (iprte_rn != NULL)) {
            fc = snmp_mib_node_find(iprte_rn, iprteidx[level], &iprte_n);

            if (fc == 0) {
                /* iprteidx[level] does not exist */
                del_cnt  = 0;
                iprte_rn = NULL;
            } else if (fc == 1) {
                del_rn[del_cnt] = iprte_rn;
                del_n[del_cnt]  = iprte_n;
                del_cnt++;
                iprte_rn = (struct mib_list_rootnode *)(iprte_n->nptr);
            } else if (fc == 2) {
                /* reset delete (2 or more childs) */
                del_cnt  = 0;
                iprte_rn = (struct mib_list_rootnode *)(iprte_n->nptr);
            }

            level++;
        }

        /* delete marked index nodes */
        while (del_cnt > 0) {
            del_cnt--;

            iprte_rn = del_rn[del_cnt];
            iprte_n  = del_n[del_cnt];

            next     = snmp_mib_node_delete(iprte_rn, iprte_n);

            if (next != NULL) {
                LWIP_ASSERT("next_count == 0", next->count == 0);
                snmp_mib_lrn_free(next);
            }
        }
    }

    /* disable getnext traversal on empty table */
    if (iprtetree_root.count == 0) {
        iprtetable.maxlength = 0;
    }
}

/**
 * @brief 递增 MIB-II icmpInMsgs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.1，累计收到的 ICMP 报文总数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpinmsgs(void)
{
    icmpinmsgs++;
}

/**
 * @brief 递增 MIB-II icmpInErrors 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.2，累计收到的错误 ICMP 报文数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpinerrors(void)
{
    icmpinerrors++;
}

/**
 * @brief 递增 MIB-II icmpInDestUnreachs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.3，累计收到的目的不可达报文数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpindestunreachs(void)
{
    icmpindestunreachs++;
}

/**
 * @brief 递增 MIB-II icmpInTimeExcds 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.4，累计收到的超时报文数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpintimeexcds(void)
{
    icmpintimeexcds++;
}

/**
 * @brief 递增 MIB-II icmpInParmProbs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.5，累计收到的参数问题报文数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpinparmprobs(void)
{
    icmpinparmprobs++;
}

/**
 * @brief 递增 MIB-II icmpInSrcQuenchs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.6，累计收到的源抑制报文数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpinsrcquenchs(void)
{
    icmpinsrcquenchs++;
}

/**
 * @brief 递增 MIB-II icmpInRedirects 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.7，累计收到的重定向报文数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpinredirects(void)
{
    icmpinredirects++;
}

/**
 * @brief 递增 MIB-II icmpInEchos 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.8，累计收到的回显请求（Echo Request）数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpinechos(void)
{
    icmpinechos++;
}

/**
 * @brief 递增 MIB-II icmpInEchoReps 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.9，累计收到的回显应答（Echo Reply）数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpinechoreps(void)
{
    icmpinechoreps++;
}

/**
 * @brief 递增 MIB-II icmpInTimestamps 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.10，累计收到的时间戳请求数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpintimestamps(void)
{
    icmpintimestamps++;
}

/**
 * @brief 递增 MIB-II icmpInTimestampReps 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.11，累计收到的时间戳应答数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpintimestampreps(void)
{
    icmpintimestampreps++;
}

/**
 * @brief 递增 MIB-II icmpInAddrMasks 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.12，累计收到的地址掩码请求数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpinaddrmasks(void)
{
    icmpinaddrmasks++;
}

/**
 * @brief 递增 MIB-II icmpInAddrMaskReps 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.13，累计收到的地址掩码应答数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpinaddrmaskreps(void)
{
    icmpinaddrmaskreps++;
}

/**
 * @brief 递增 MIB-II icmpOutMsgs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.14，累计尝试发送的 ICMP 报文总数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpoutmsgs(void)
{
    icmpoutmsgs++;
}

/**
 * @brief 递增 MIB-II icmpOutErrors 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.15，累计因 ICMP 层问题而未能发出的报文数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpouterrors(void)
{
    icmpouterrors++;
}

/**
 * @brief 递增 MIB-II icmpOutDestUnreachs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.16，累计发出的目的不可达报文数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpoutdestunreachs(void)
{
    icmpoutdestunreachs++;
}

/**
 * @brief 递增 MIB-II icmpOutTimeExcds 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.17，累计发出的超时报文数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpouttimeexcds(void)
{
    icmpouttimeexcds++;
}

/**
 * @brief 递增 MIB-II icmpOutParmProbs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.18，累计发出的参数问题报文数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpoutparmprobs(void)
{
    icmpoutparmprobs++;
}

/**
 * @brief 递增 MIB-II icmpOutSrcQuenchs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.19，累计发出的源抑制报文数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpoutsrcquenchs(void)
{
    icmpoutsrcquenchs++;
}

/**
 * @brief 递增 MIB-II icmpOutRedirects 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.20，累计发出的重定向报文数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpoutredirects(void)
{
    icmpoutredirects++;
}

/**
 * @brief 递增 MIB-II icmpOutEchos 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.21，累计发出的回显请求数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpoutechos(void)
{
    icmpoutechos++;
}

/**
 * @brief 递增 MIB-II icmpOutEchoReps 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.22，累计发出的回显应答数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpoutechoreps(void)
{
    icmpoutechoreps++;
}

/**
 * @brief 递增 MIB-II icmpOutTimestamps 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.23，累计发出的时间戳请求数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpouttimestamps(void)
{
    icmpouttimestamps++;
}

/**
 * @brief 递增 MIB-II icmpOutTimestampReps 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.24，累计发出的时间戳应答数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpouttimestampreps(void)
{
    icmpouttimestampreps++;
}

/**
 * @brief 递增 MIB-II icmpOutAddrMasks 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.25，累计发出的地址掩码请求数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpoutaddrmasks(void)
{
    icmpoutaddrmasks++;
}

/**
 * @brief 递增 MIB-II icmpOutAddrMaskReps 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.5.26，累计发出的地址掩码应答数；该计数值由 icmp_get_value() 读出后装入响应。
 */
void snmp_inc_icmpoutaddrmaskreps(void)
{
    icmpoutaddrmaskreps++;
}

/**
 * @brief 递增 MIB-II tcpActiveOpens 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.6.5，累计由本机主动发起的 TCP 连接数；该计数值由 tcp_get_value() 读出后装入响应。
 */
void snmp_inc_tcpactiveopens(void)
{
    tcpactiveopens++;
}

/**
 * @brief 递增 MIB-II tcpPassiveOpens 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.6.6，累计由对端发起、本机被动建立的 TCP 连接数；该计数值由 tcp_get_value() 读出后装入响应。
 */
void snmp_inc_tcppassiveopens(void)
{
    tcppassiveopens++;
}

/**
 * @brief 递增 MIB-II tcpAttemptFails 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.6.7，累计连接尝试失败次数；该计数值由 tcp_get_value() 读出后装入响应。
 */
void snmp_inc_tcpattemptfails(void)
{
    tcpattemptfails++;
}

/**
 * @brief 递增 MIB-II tcpEstabResets 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.6.8，累计已建立连接被复位（RST）的次数；该计数值由 tcp_get_value() 读出后装入响应。
 */
void snmp_inc_tcpestabresets(void)
{
    tcpestabresets++;
}

/**
 * @brief 递增 MIB-II tcpInSegs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.6.10，累计收到的 TCP 报文段数；该计数值由 tcp_get_value() 读出后装入响应。
 */
void snmp_inc_tcpinsegs(void)
{
    tcpinsegs++;
}

/**
 * @brief 递增 MIB-II tcpOutSegs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.6.11，累计发出的 TCP 报文段数（不含重传）；该计数值由 tcp_get_value() 读出后装入响应。
 */
void snmp_inc_tcpoutsegs(void)
{
    tcpoutsegs++;
}

/**
 * @brief 递增 MIB-II tcpRetransSegs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.6.12，累计重传的 TCP 报文段数；该计数值由 tcp_get_value() 读出后装入响应。
 */
void snmp_inc_tcpretranssegs(void)
{
    tcpretranssegs++;
}

/**
 * @brief 递增 MIB-II tcpInErrs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.6.14，累计收到的错误 TCP 报文段数；该计数值由 tcp_get_value() 读出后装入响应。
 */
void snmp_inc_tcpinerrs(void)
{
    tcpinerrs++;
}

/**
 * @brief 递增 MIB-II tcpOutRsts 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.6.15，累计发出的 RST 报文段数；该计数值由 tcp_get_value() 读出后装入响应。
 */
void snmp_inc_tcpoutrsts(void)
{
    tcpoutrsts++;
}

/**
 * @brief 递增 MIB-II udpInDatagrams 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.7.1，累计递交给 UDP 用户的报文总数；该计数值由 udp_get_value() 读出后装入响应。
 */
void snmp_inc_udpindatagrams(void)
{
    udpindatagrams++;
}

/**
 * @brief 递增 MIB-II udpNoPorts 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.7.2，累计目的端口无监听者而丢弃的报文数；该计数值由 udp_get_value() 读出后装入响应。
 */
void snmp_inc_udpnoports(void)
{
    udpnoports++;
}

/**
 * @brief 递增 MIB-II udpInErrors 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.7.3，累计因格式或校验错误而丢弃的 UDP 报文数；该计数值由 udp_get_value() 读出后装入响应。
 */
void snmp_inc_udpinerrors(void)
{
    udpinerrors++;
}

/**
 * @brief 递增 MIB-II udpOutDatagrams 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.7.4，累计发出的 UDP 报文数；该计数值由 udp_get_value() 读出后装入响应。
 */
void snmp_inc_udpoutdatagrams(void)
{
    udpoutdatagrams++;
}

/**
 * @brief 把 UDP 控制块索引插入 udpTable 的索引树
 *
 * @details 索引为 5 段：本地地址的 4 个字节加上本地端口
 *          （.1.3.6.1.2.1.7.5）；逐级插入 udp_root，缺失的中间层分配链表根
 *          节点，插到第 4 级节点时挂上 udpentry_get_object_def/
 *          udpentry_get_value 回调，set 回调为 noleafs_*。最后把
 *          udptable.maxlength 置 1。
 *
 * @param[in] pcb 要登记的 UDP 控制块
 */
void snmp_insert_udpidx_tree(struct udp_pcb *pcb)
{
    struct mib_list_rootnode *udp_rn;
    struct mib_list_node     *udp_node;
    s32_t                     udpidx[5];
    u8_t                      level;

    LWIP_ASSERT("pcb != NULL", pcb != NULL);
    snmp_iptooid(&pcb->local_ip, &udpidx[0]);
    udpidx[4] = pcb->local_port;

    udp_rn    = &udp_root;

    for (level = 0; level < 5; level++) {
        udp_node = NULL;
        snmp_mib_node_insert(udp_rn, udpidx[level], &udp_node);

        if ((level != 4) && (udp_node != NULL)) {
            if (udp_node->nptr == NULL) {
                udp_rn         = snmp_mib_lrn_alloc();
                udp_node->nptr = (struct mib_node *)udp_rn;

                if (udp_rn != NULL) {
                    if (level == 3) {
                        udp_rn->get_object_def = udpentry_get_object_def;
                        udp_rn->get_value      = udpentry_get_value;
                        udp_rn->set_test       = noleafs_set_test;
                        udp_rn->set_value      = noleafs_set_value;
                    }
                } else {
                    /* udp_rn == NULL, malloc failure */
                    LWIP_DEBUGF(SNMP_MIB_DEBUG, ("snmp_insert_udpidx_tree() insert failed, mem full"));
                    break;
                }
            } else {
                udp_rn = (struct mib_list_rootnode *)udp_node->nptr;
            }
        }
    }

    udptable.maxlength = 1;
}

/**
 * @brief 从 udpTable 的索引树中删除 UDP 控制块索引
 *
 * @details 先遍历 udp_pcbs 统计与 pcb 本地地址和端口都相同的绑定数：只有
 *          唯一绑定时才真正删除索引，避免端口复用或临时输出 pcb 让仍在使用的
 *          表项提前消失。删除时自顶向下标记，遇到多子节点层清空标记、遇到
 *          不存在的子标识则放弃；随后逆序删除并释放孤儿子树，表空时把
 *          udptable.maxlength 置 0。
 *
 * @param[in] pcb 要注销的 UDP 控制块
 */
void snmp_delete_udpidx_tree(struct udp_pcb *pcb)
{
    struct udp_pcb           *npcb;
    struct mib_list_rootnode *udp_rn, *next, *del_rn[5];
    struct mib_list_node     *udp_n, *del_n[5];
    s32_t                     udpidx[5];
    u8_t                      bindings, fc, level, del_cnt;

    LWIP_ASSERT("pcb != NULL", pcb != NULL);
    snmp_iptooid(&pcb->local_ip, &udpidx[0]);
    udpidx[4] = pcb->local_port;

    /* count PCBs for a given binding
       (e.g. when reusing ports or for temp output PCBs) */
    bindings  = 0;
    npcb      = udp_pcbs;

    while ((npcb != NULL)) {
        if (ip_addr_cmp(&npcb->local_ip, &pcb->local_ip) && (npcb->local_port == udpidx[4])) {
            bindings++;
        }

        npcb = npcb->next;
    }

    if (bindings == 1) {
        /* selectively remove */
        /* mark nodes for deletion */
        level   = 0;
        del_cnt = 0;
        udp_rn  = &udp_root;

        while ((level < 5) && (udp_rn != NULL)) {
            fc = snmp_mib_node_find(udp_rn, udpidx[level], &udp_n);

            if (fc == 0) {
                /* udpidx[level] does not exist */
                del_cnt = 0;
                udp_rn  = NULL;
            } else if (fc == 1) {
                del_rn[del_cnt] = udp_rn;
                del_n[del_cnt]  = udp_n;
                del_cnt++;
                udp_rn = (struct mib_list_rootnode *)(udp_n->nptr);
            } else if (fc == 2) {
                /* reset delete (2 or more childs) */
                del_cnt = 0;
                udp_rn  = (struct mib_list_rootnode *)(udp_n->nptr);
            }

            level++;
        }

        /* delete marked index nodes */
        while (del_cnt > 0) {
            del_cnt--;

            udp_rn = del_rn[del_cnt];
            udp_n  = del_n[del_cnt];

            next   = snmp_mib_node_delete(udp_rn, udp_n);

            if (next != NULL) {
                LWIP_ASSERT("next_count == 0", next->count == 0);
                snmp_mib_lrn_free(next);
            }
        }
    }

    /* disable getnext traversal on empty table */
    if (udp_root.count == 0) {
        udptable.maxlength = 0;
    }
}

/**
 * @brief 递增 MIB-II snmpInPkts 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.1，累计从传输层收到的 SNMP 报文数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpinpkts(void)
{
    snmpinpkts++;
}

/**
 * @brief 递增 MIB-II snmpOutPkts 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.2，累计发往传输层的 SNMP 报文数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpoutpkts(void)
{
    snmpoutpkts++;
}

/**
 * @brief 递增 MIB-II snmpInBadVersions 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.3，累计版本号不受支持的 SNMP 报文数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpinbadversions(void)
{
    snmpinbadversions++;
}

/**
 * @brief 递增 MIB-II snmpInBadCommunityNames 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.4，累计使用了未知 community 的报文数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpinbadcommunitynames(void)
{
    snmpinbadcommunitynames++;
}

/**
 * @brief 递增 MIB-II snmpInBadCommunityUses 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.5，累计 community 不允许该操作的报文数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpinbadcommunityuses(void)
{
    snmpinbadcommunityuses++;
}

/**
 * @brief 递增 MIB-II snmpInASNParseErrs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.6，累计 ASN.1 或 BER 解析失败的报文数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpinasnparseerrs(void)
{
    snmpinasnparseerrs++;
}

/**
 * @brief 递增 MIB-II snmpInTooBigs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.8，累计收到的 error-status 为 tooBig 的 PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpintoobigs(void)
{
    snmpintoobigs++;
}

/**
 * @brief 递增 MIB-II snmpInNoSuchNames 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.9，累计收到的 error-status 为 noSuchName 的 PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpinnosuchnames(void)
{
    snmpinnosuchnames++;
}

/**
 * @brief 递增 MIB-II snmpInBadValues 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.10，累计收到的 error-status 为 badValue 的 PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpinbadvalues(void)
{
    snmpinbadvalues++;
}

/**
 * @brief 递增 MIB-II snmpInReadOnlys 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.11，累计收到的 error-status 为 readOnly 的 PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpinreadonlys(void)
{
    snmpinreadonlys++;
}

/**
 * @brief 递增 MIB-II snmpInGenErrs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.12，累计收到的 error-status 为 genErr 的 PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpingenerrs(void)
{
    snmpingenerrs++;
}

/**
 * @brief 累加 MIB-II snmpInTotalReqVars 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.13，把入参 value 累加到该计数器，累计请求 PDU 中有效变量绑定（varbind）的个数；
 *          该计数值由 snmp_get_value() 读出后装入响应。
 *
 * @param[in] value 本次新增的计数增量
 */
void snmp_add_snmpintotalreqvars(u8_t value)
{
    snmpintotalreqvars += value;
}

/**
 * @brief 累加 MIB-II snmpInTotalSetVars 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.14，把入参 value 累加到该计数器，累计 SET 请求中变量绑定的个数；
 *          该计数值由 snmp_get_value() 读出后装入响应。
 *
 * @param[in] value 本次新增的计数增量
 */
void snmp_add_snmpintotalsetvars(u8_t value)
{
    snmpintotalsetvars += value;
}

/**
 * @brief 递增 MIB-II snmpInGetRequests 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.15，累计收到的 GetRequest PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpingetrequests(void)
{
    snmpingetrequests++;
}

/**
 * @brief 递增 MIB-II snmpInGetNexts 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.16，累计收到的 GetNextRequest PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpingetnexts(void)
{
    snmpingetnexts++;
}

/**
 * @brief 递增 MIB-II snmpInSetRequests 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.17，累计收到的 SetRequest PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpinsetrequests(void)
{
    snmpinsetrequests++;
}

/**
 * @brief 递增 MIB-II snmpInGetResponses 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.18，累计收到的 GetResponse PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpingetresponses(void)
{
    snmpingetresponses++;
}

/**
 * @brief 递增 MIB-II snmpInTraps 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.19，累计收到的 Trap PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpintraps(void)
{
    snmpintraps++;
}

/**
 * @brief 递增 MIB-II snmpOutTooBigs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.20，累计发出的 error-status 为 tooBig 的 PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpouttoobigs(void)
{
    snmpouttoobigs++;
}

/**
 * @brief 递增 MIB-II snmpOutNoSuchNames 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.21，累计发出的 error-status 为 noSuchName 的 PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpoutnosuchnames(void)
{
    snmpoutnosuchnames++;
}

/**
 * @brief 递增 MIB-II snmpOutBadValues 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.22，累计发出的 error-status 为 badValue 的 PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpoutbadvalues(void)
{
    snmpoutbadvalues++;
}

/**
 * @brief 递增 MIB-II snmpOutGenErrs 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.24，累计发出的 error-status 为 genErr 的 PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpoutgenerrs(void)
{
    snmpoutgenerrs++;
}

/**
 * @brief 递增 MIB-II snmpOutGetRequests 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.25，累计发出的 GetRequest PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpoutgetrequests(void)
{
    snmpoutgetrequests++;
}

/**
 * @brief 递增 MIB-II snmpOutGetNexts 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.26，累计发出的 GetNextRequest PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpoutgetnexts(void)
{
    snmpoutgetnexts++;
}

/**
 * @brief 递增 MIB-II snmpOutSetRequests 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.27，累计发出的 SetRequest PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpoutsetrequests(void)
{
    snmpoutsetrequests++;
}

/**
 * @brief 递增 MIB-II snmpOutGetResponses 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.28，累计发出的 GetResponse PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpoutgetresponses(void)
{
    snmpoutgetresponses++;
}

/**
 * @brief 递增 MIB-II snmpOutTraps 计数器
 *
 * @details 对应 OID .1.3.6.1.2.1.11.29，累计发出的 Trap PDU 数；该计数值由 snmp_get_value() 读出后装入响应。
 */
void snmp_inc_snmpouttraps(void)
{
    snmpouttraps++;
}

/**
 * @brief 取出 mib-2.snmp 组的对象标识符地址
 *
 * @details 返回静态 snmpgrp_id（.1.3.6.1.2.1.11），通用 trap 的 enterprise 字段
 *          使用该 OID（RFC1215）。
 *
 * @param[out] oid 返回指向 snmp 组 OID 的指针
 */
void snmp_get_snmpgrpid_ptr(struct snmp_obj_id **oid)
{
    *oid = &snmpgrp_id;
}

/**
 * @brief 设置 snmpEnableAuthenTraps 的存储指针
 *
 * @details 对应 OID .1.3.6.1.2.1.11.30；把该可写对象重定向到调用者提供的
 *          存储（一般是可写的非易失内存）。value 为 NULL 时保持原有指针，
 *          此时该对象只接受与默认值相同的写入。
 *
 * @param[in] value 新的取值存储地址，NULL 表示不修改
 */
void snmp_set_snmpenableauthentraps(u8_t *value)
{
    if (value != NULL) {
        snmpenableauthentraps_ptr = value;
    }
}

/**
 * @brief 读取 snmpEnableAuthenTraps 的当前值
 *
 * @details 直接从 snmpenableauthentraps_ptr 指向的存储取值：1 表示启用
 *          认证失败 trap，2 表示禁用。snmp_authfail_trap() 依赖该值决定是否
 *          发送 trap。
 *
 * @param[out] value 返回当前取值（1 启用，2 禁用）
 */
void snmp_get_snmpenableauthentraps(u8_t *value)
{
    *value = *snmpenableauthentraps_ptr;
}

/**
 * @brief 空叶节点的对象定义回调（占位实现）
 *
 * @details 不解析任何标识，直接把 od->instance 置为 MIB_OBJECT_NONE，
 *          表示该节点下没有可访问对象；用于表索引中间层和不可写节点。
 *
 * @param[in]  ident_len 子标识个数（未使用）
 * @param[in]  ident     子标识数组（未使用）
 * @param[out] od        返回的对象定义，instance 被置为 MIB_OBJECT_NONE
 */
void noleafs_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od)
{
    LWIP_UNUSED_ARG(ident_len);
    LWIP_UNUSED_ARG(ident);
    od->instance = MIB_OBJECT_NONE;
}

/**
 * @brief 空叶节点的取值回调（占位实现）
 *
 * @details 不做任何事，参数全部忽略；此类节点不会真正被取值。
 *
 * @param[in] od    对象定义（未使用）
 * @param[in] len   值缓冲区长度（未使用）
 * @param[in] value 值缓冲区（未使用）
 */
void noleafs_get_value(struct obj_def *od, u16_t len, void *value)
{
    LWIP_UNUSED_ARG(od);
    LWIP_UNUSED_ARG(len);
    LWIP_UNUSED_ARG(value);
}

/**
 * @brief 空叶节点的写测试回调（占位实现）
 *
 * @details 始终返回 0，表示这些对象不可写，SET 请求会被拒绝。
 *
 * @param[in] od    对象定义（未使用）
 * @param[in] len   值长度（未使用）
 * @param[in] value 待写入的值（未使用）
 *
 * @return 恒为 0（不可写）
 */
u8_t noleafs_set_test(struct obj_def *od, u16_t len, void *value)
{
    LWIP_UNUSED_ARG(od);
    LWIP_UNUSED_ARG(len);
    LWIP_UNUSED_ARG(value);
    /* can't set */
    return 0;
}

/**
 * @brief 空叶节点的写值回调（占位实现）
 *
 * @details 不做任何事；由于 noleafs_set_test() 恒返回 0，本函数不会被调用。
 *
 * @param[in] od    对象定义（未使用）
 * @param[in] len   值长度（未使用）
 * @param[in] value 待写入的值（未使用）
 */
void noleafs_set_value(struct obj_def *od, u16_t len, void *value)
{
    LWIP_UNUSED_ARG(od);
    LWIP_UNUSED_ARG(len);
    LWIP_UNUSED_ARG(value);
}

/**
 * @brief 返回 mib-2.system 组标量对象的定义
 *
 * @details 把 ident 回退到对象名并补上实例深度，要求 ident_len 为 2（即
 *          objectname.0 形式）；随后按子标识选择对象：sysDescr(1)、
 *          sysObjectID(2)、sysUpTime(3)、sysServices(7) 只读，sysContact(4)、
 *          sysName(5)、sysLocation(6) 可读写，并填写对应的 ASN.1 类型与值长度
 *          （字符串取当前长度指针的值，OID 取 sysobjid.len*4）。其它子标识
 *          或无实例号时把 instance 置为 MIB_OBJECT_NONE。
 *
 * @param[in]  ident_len 子标识个数（含实例号）
 * @param[in]  ident     指向 objectname.0 的子标识数组
 * @param[out] od        返回的对象定义
 */
static void system_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od)
{
    u8_t id;

    /* return to object name, adding index depth (1) */
    ident_len += 1;
    ident -= 1;

    if (ident_len == 2) {
        od->id_inst_len = ident_len;
        od->id_inst_ptr = ident;

        LWIP_ASSERT("invalid id", (ident[0] >= 0) && (ident[0] <= 0xff));
        id = (u8_t)ident[0];
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("get_object_def system.%" U16_F ".0\n", (u16_t)id));

        switch (id) {
            case 1: /* sysDescr */
                od->instance = MIB_OBJECT_SCALAR;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OC_STR);
                od->v_len    = *sysdescr_len_ptr;
                break;

            case 2: /* sysObjectID */
                od->instance = MIB_OBJECT_SCALAR;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OBJ_ID);
                od->v_len    = sysobjid.len * sizeof(s32_t);
                break;

            case 3: /* sysUpTime */
                od->instance = MIB_OBJECT_SCALAR;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_TIMETICKS);
                od->v_len    = sizeof(u32_t);
                break;

            case 4: /* sysContact */
                od->instance = MIB_OBJECT_SCALAR;
                od->access   = MIB_OBJECT_READ_WRITE;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OC_STR);
                od->v_len    = *syscontact_len_ptr;
                break;

            case 5: /* sysName */
                od->instance = MIB_OBJECT_SCALAR;
                od->access   = MIB_OBJECT_READ_WRITE;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OC_STR);
                od->v_len    = *sysname_len_ptr;
                break;

            case 6: /* sysLocation */
                od->instance = MIB_OBJECT_SCALAR;
                od->access   = MIB_OBJECT_READ_WRITE;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OC_STR);
                od->v_len    = *syslocation_len_ptr;
                break;

            case 7: /* sysServices */
                od->instance = MIB_OBJECT_SCALAR;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG);
                od->v_len    = sizeof(s32_t);
                break;

            default:
                LWIP_DEBUGF(SNMP_MIB_DEBUG, ("system_get_object_def: no such object\n"));
                od->instance = MIB_OBJECT_NONE;
                break;
        };
    } else {
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("system_get_object_def: no scalar\n"));
        od->instance = MIB_OBJECT_NONE;
    }
}

/**
 * @brief 读取 mib-2.system 组标量对象的值
 *
 * @details 依据 od->id_inst_ptr[0] 分派：sysDescr/sysContact/sysName/
 *          sysLocation 通过 ocstrncpy() 从各自指针拷贝 len 个字节；
 *          sysObjectID 通过 objectidncpy() 拷贝 sysobjid.id 的
 *          len/sizeof(s32_t) 个子标识；sysUpTime 调用 snmp_get_sysuptime() 刷新
 *          并输出；sysServices 输出常量 sysservices（由 SNMP_SYSSERVICES 决定）。
 *
 * @param[in]  od    对象定义（id_inst_ptr[0] 为列号）
 * @param[in]  len   值缓冲区可用长度（字节）
 * @param[out] value 返回值缓冲区
 */
static void system_get_value(struct obj_def *od, u16_t len, void *value)
{
    u8_t id;

    LWIP_ASSERT("invalid id", (od->id_inst_ptr[0] >= 0) && (od->id_inst_ptr[0] <= 0xff));
    id = (u8_t)od->id_inst_ptr[0];

    switch (id) {
        case 1: /* sysDescr */
            ocstrncpy((u8_t *)value, sysdescr_ptr, len);
            break;

        case 2: /* sysObjectID */
            objectidncpy((s32_t *)value, (s32_t *)sysobjid.id, (u8_t)(len / sizeof(s32_t)));
            break;

        case 3: /* sysUpTime */
        {
            snmp_get_sysuptime((u32_t *)value);
        } break;

        case 4: /* sysContact */
            ocstrncpy((u8_t *)value, syscontact_ptr, len);
            break;

        case 5: /* sysName */
            ocstrncpy((u8_t *)value, sysname_ptr, len);
            break;

        case 6: /* sysLocation */
            ocstrncpy((u8_t *)value, syslocation_ptr, len);
            break;

        case 7: /* sysServices */
        {
            s32_t *sint_ptr = (s32_t *)value;
            *sint_ptr       = sysservices;
        } break;
        default:
            break;
    };
}

/**
 * @brief 检查 mib-2.system 组对象是否允许写入
 *
 * @details 仅 sysContact(4)、sysName(5)、sysLocation(6) 可写，且要求对应
 *          指针已由 snmp_set_syscontact()/snmp_set_sysname()/
 *          snmp_set_syslocation() 重定向到默认缓冲区之外的可写存储，同时长度
 *          不得超过 255 字节。其它列或条件不满足时返回 0。
 *
 * @param[in] od    对象定义（id_inst_ptr[0] 为列号）
 * @param[in] len   待写入值的长度
 * @param[in] value 待写入的值（未使用）
 *
 * @return 1 允许写入；0 拒绝写入
 */
static u8_t system_set_test(struct obj_def *od, u16_t len, void *value)
{
    u8_t id, set_ok;

    LWIP_UNUSED_ARG(value);
    set_ok = 0;
    LWIP_ASSERT("invalid id", (od->id_inst_ptr[0] >= 0) && (od->id_inst_ptr[0] <= 0xff));
    id = (u8_t)od->id_inst_ptr[0];

    switch (id) {
        case 4: /* sysContact */
            if ((syscontact_ptr != syscontact_default) && (len <= 255)) {
                set_ok = 1;
            }

            break;

        case 5: /* sysName */
            if ((sysname_ptr != sysname_default) && (len <= 255)) {
                set_ok = 1;
            }

            break;

        case 6: /* sysLocation */
            if ((syslocation_ptr != syslocation_default) && (len <= 255)) {
                set_ok = 1;
            }

            break;
        default:
            break;
    };

    return set_ok;
}

/**
 * @brief 写入 mib-2.system 组中可写的字符串对象
 *
 * @details 依据 od->id_inst_ptr[0] 分派到 sysContact(4)、sysName(5) 或
 *          sysLocation(6)：把 value 中的 len 个字节拷贝到对应缓冲区，并更新
 *          对应的长度变量。调用前必须已通过 system_set_test() 的检查。
 *
 * @param[in] od    对象定义（id_inst_ptr[0] 为列号）
 * @param[in] len   待写入值的长度（断言不超过 255）
 * @param[in] value 待写入的值
 */
static void system_set_value(struct obj_def *od, u16_t len, void *value)
{
    u8_t id;

    LWIP_ASSERT("invalid len", len <= 0xff);
    LWIP_ASSERT("invalid id", (od->id_inst_ptr[0] >= 0) && (od->id_inst_ptr[0] <= 0xff));
    id = (u8_t)od->id_inst_ptr[0];

    switch (id) {
        case 4: /* sysContact */
            ocstrncpy(syscontact_ptr, (u8_t *)value, len);
            *syscontact_len_ptr = (u8_t)len;
            break;

        case 5: /* sysName */
            ocstrncpy(sysname_ptr, (u8_t *)value, len);
            *sysname_len_ptr = (u8_t)len;
            break;

        case 6: /* sysLocation */
            ocstrncpy(syslocation_ptr, (u8_t *)value, len);
            *syslocation_len_ptr = (u8_t)len;
            break;
        default:
            break;
    };
}

/**
 * @brief 返回 mib-2.interfaces 组标量 ifNumber 的对象定义
 *
 * @details 回退到对象名并补上实例深度，要求 ident_len 为 2（ifNumber.0）；
 *          满足时把对象定义为只读的 INTEGER 标量，值长度 sizeof(s32_t)，
 *          否则 instance 置为 MIB_OBJECT_NONE。
 *
 * @param[in]  ident_len 子标识个数（含实例号）
 * @param[in]  ident     指向 objectname.index 的子标识数组
 * @param[out] od        返回的对象定义
 */
static void interfaces_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od)
{
    /* return to object name, adding index depth (1) */
    ident_len += 1;
    ident -= 1;

    if (ident_len == 2) {
        od->id_inst_len = ident_len;
        od->id_inst_ptr = ident;

        od->instance    = MIB_OBJECT_SCALAR;
        od->access      = MIB_OBJECT_READ_ONLY;
        od->asn_type    = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG);
        od->v_len       = sizeof(s32_t);
    } else {
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("interfaces_get_object_def: no scalar\n"));
        od->instance = MIB_OBJECT_NONE;
    }
}

/**
 * @brief 读取 ifNumber（当前接口数量）
 *
 * @details 当实例标识为 1 时，把 iflist_root.count（ifTable 已登记的接口数）
 *          写入 value；len 未使用。
 *
 * @param[in]  od    对象定义（id_inst_ptr[0] 为实例号）
 * @param[in]  len   值缓冲区长度（未使用）
 * @param[out] value 返回值缓冲区，写入 s32_t 形式的接口数量
 */
static void interfaces_get_value(struct obj_def *od, u16_t len, void *value)
{
    LWIP_UNUSED_ARG(len);

    if (od->id_inst_ptr[0] == 1) {
        s32_t *sint_ptr = (s32_t *)value;
        *sint_ptr       = iflist_root.count;
    }
}

/**
 * @brief 返回 mib-2.interfaces.ifTable.ifEntry 各列的对象定义
 *
 * @details 回退到对象名并补上实例深度，要求 ident_len 为 2（列号.ifIndex）；
 *          按列号填写对象类型：ifIndex/ifType/ifMtu/ifOperStatus 为只读
 *          INTEGER；ifDescr 为只读 OCTET STRING，长度暂定 2（即 netif->name
 *          的长度）；ifSpeed/ifOutQLen 为只读 Gauge；ifPhysAddress 为只读
 *          OCTET STRING，长度取自对应 netif 的 hwaddr_len；ifAdminStatus 为
 *          可读写 INTEGER；ifLastChange 为 TimeTicks；10-20 列（各类收发
 *          计数）为 Counter；ifSpecific 为 OID，值为 zeroDotZero。其它列号
 *          或无实例号时 instance 置为 MIB_OBJECT_NONE。
 *
 * @param[in]  ident_len 子标识个数（含 ifIndex）
 * @param[in]  ident     指向 列号.ifIndex 的子标识数组
 * @param[out] od        返回的对象定义
 */
static void ifentry_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od)
{
    u8_t id;

    /* return to object name, adding index depth (1) */
    ident_len += 1;
    ident -= 1;

    if (ident_len == 2) {
        od->id_inst_len = ident_len;
        od->id_inst_ptr = ident;

        LWIP_ASSERT("invalid id", (ident[0] >= 0) && (ident[0] <= 0xff));
        id = (u8_t)ident[0];
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("get_object_def ifentry.%" U16_F "\n", (u16_t)id));

        switch (id) {
            case 1: /* ifIndex */
            case 3: /* ifType */
            case 4: /* ifMtu */
            case 8: /* ifOperStatus */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG);
                od->v_len    = sizeof(s32_t);
                break;

            case 2: /* ifDescr */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OC_STR);
                /** @todo this should be some sort of sizeof(struct netif.name) */
                od->v_len    = 2;
                break;

            case 5:  /* ifSpeed */
            case 21: /* ifOutQLen */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_GAUGE);
                od->v_len    = sizeof(u32_t);
                break;

            case 6: /* ifPhysAddress */
            {
                struct netif *netif;

                snmp_ifindextonetif(ident[1], &netif);
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OC_STR);
                od->v_len    = netif->hwaddr_len;
            } break;

            case 7: /* ifAdminStatus */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_WRITE;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG);
                od->v_len    = sizeof(s32_t);
                break;

            case 9: /* ifLastChange */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_TIMETICKS);
                od->v_len    = sizeof(u32_t);
                break;

            case 10: /* ifInOctets */
            case 11: /* ifInUcastPkts */
            case 12: /* ifInNUcastPkts */
            case 13: /* ifInDiscarts */
            case 14: /* ifInErrors */
            case 15: /* ifInUnkownProtos */
            case 16: /* ifOutOctets */
            case 17: /* ifOutUcastPkts */
            case 18: /* ifOutNUcastPkts */
            case 19: /* ifOutDiscarts */
            case 20: /* ifOutErrors */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_COUNTER);
                od->v_len    = sizeof(u32_t);
                break;

            case 22: /* ifSpecific */
                /** @note returning zeroDotZero (0.0) no media specific MIB support */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OBJ_ID);
                od->v_len    = ifspecific.len * sizeof(s32_t);
                break;

            default:
                LWIP_DEBUGF(SNMP_MIB_DEBUG, ("ifentry_get_object_def: no such object\n"));
                od->instance = MIB_OBJECT_NONE;
                break;
        };
    } else {
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("ifentry_get_object_def: no scalar\n"));
        od->instance = MIB_OBJECT_NONE;
    }
}

/**
 * @brief 读取 ifEntry 指定列的值
 *
 * @details 先用 snmp_ifindextonetif() 把 od->id_inst_ptr[1]（ifIndex）换成
 *          netif，再按列号取值：ifIndex 回写索引；ifDescr 拷贝 netif->name；
 *          ifType/ifMtu/ifSpeed 分别取 link_type/mtu/link_speed；
 *          ifPhysAddress 拷贝 hwaddr；ifAdminStatus 在 up 且 link up 时为 1、
 *          up 但 link down 时为 7（lowerLayerDown）、down 时为 2；
 *          ifOperStatus 在 up 时为 1、否则为 2；ifLastChange 取 netif->ts；
 *          10-13、16-19 列取 ifinoctets/ifinucastpkts/ifinnucastpkts/
 *          ifindiscards/ifoutoctets/ifoutucastpkts/ifoutnucastpkts/
 *          ifoutdiscards；ifInErrors、ifInUnknownProtos、ifOutErrors、
 *          ifOutQLen 尚无实现，固定返回 0；ifSpecific 返回 ifspecific（0.0）。
 *
 * @param[in]  od    对象定义（id_inst_ptr[0] 为列号，[1] 为 ifIndex）
 * @param[in]  len   值缓冲区可用长度（字节）
 * @param[out] value 返回值缓冲区
 */
static void ifentry_get_value(struct obj_def *od, u16_t len, void *value)
{
    struct netif *netif;
    u8_t          id;

    snmp_ifindextonetif(od->id_inst_ptr[1], &netif);
    LWIP_ASSERT("invalid id", (od->id_inst_ptr[0] >= 0) && (od->id_inst_ptr[0] <= 0xff));
    id = (u8_t)od->id_inst_ptr[0];

    switch (id) {
        case 1: /* ifIndex */
        {
            s32_t *sint_ptr = (s32_t *)value;
            *sint_ptr       = od->id_inst_ptr[1];
        } break;

        case 2: /* ifDescr */
            ocstrncpy((u8_t *)value, (u8_t *)netif->name, len);
            break;

        case 3: /* ifType */
        {
            s32_t *sint_ptr = (s32_t *)value;
            *sint_ptr       = netif->link_type;
        } break;

        case 4: /* ifMtu */
        {
            s32_t *sint_ptr = (s32_t *)value;
            *sint_ptr       = netif->mtu;
        } break;

        case 5: /* ifSpeed */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = netif->link_speed;
        } break;

        case 6: /* ifPhysAddress */
            ocstrncpy((u8_t *)value, netif->hwaddr, len);
            break;

        case 7: /* ifAdminStatus */
        {
            s32_t *sint_ptr = (s32_t *)value;

            if (netif_is_up(netif)) {
                if (netif_is_link_up(netif)) {
                    *sint_ptr = 1; /* up */
                } else {
                    *sint_ptr = 7; /* lowerLayerDown */
                }
            } else {
                *sint_ptr = 2;     /* down */
            }
        } break;

        case 8: /* ifOperStatus */
        {
            s32_t *sint_ptr = (s32_t *)value;

            if (netif_is_up(netif)) {
                *sint_ptr = 1;
            } else {
                *sint_ptr = 2;
            }
        } break;

        case 9: /* ifLastChange */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = netif->ts;
        } break;

        case 10: /* ifInOctets */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = netif->ifinoctets;
        } break;

        case 11: /* ifInUcastPkts */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = netif->ifinucastpkts;
        } break;

        case 12: /* ifInNUcastPkts */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = netif->ifinnucastpkts;
        } break;

        case 13: /* ifInDiscarts */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = netif->ifindiscards;
        } break;

        case 14: /* ifInErrors */
        case 15: /* ifInUnkownProtos */
            /** @todo add these counters! */
            {
                u32_t *uint_ptr = (u32_t *)value;
                *uint_ptr       = 0;
            }
            break;

        case 16: /* ifOutOctets */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = netif->ifoutoctets;
        } break;

        case 17: /* ifOutUcastPkts */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = netif->ifoutucastpkts;
        } break;

        case 18: /* ifOutNUcastPkts */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = netif->ifoutnucastpkts;
        } break;

        case 19: /* ifOutDiscarts */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = netif->ifoutdiscards;
        } break;

        case 20: /* ifOutErrors */
            /** @todo add this counter! */
            {
                u32_t *uint_ptr = (u32_t *)value;
                *uint_ptr       = 0;
            }
            break;

        case 21: /* ifOutQLen */
            /** @todo figure out if this must be 0 (no queue) or 1? */
            {
                u32_t *uint_ptr = (u32_t *)value;
                *uint_ptr       = 0;
            }
            break;

        case 22: /* ifSpecific */
            objectidncpy((s32_t *)value, (s32_t *)ifspecific.id, (u8_t)(len / sizeof(s32_t)));
            break;
        default:
            break;
    };
}

#if !SNMP_SAFE_REQUESTS

/**
 * @brief 检查 ifEntry 指定列是否允许写入
 *
 * @details 仅 ifAdminStatus(7) 可写，且取值必须为 1（up）或 2（down）；
 *          其它列或其它取值返回 0。仅在 SNMP_SAFE_REQUESTS 关闭时编译。
 *
 * @param[in] od    对象定义（id_inst_ptr[0] 为列号，[1] 为 ifIndex）
 * @param[in] len   值长度（未使用）
 * @param[in] value 待写入的值，按 s32_t 解释
 *
 * @return 1 允许写入；0 拒绝写入
 */
static u8_t ifentry_set_test(struct obj_def *od, u16_t len, void *value)
{
    struct netif *netif;
    u8_t          id, set_ok;
    LWIP_UNUSED_ARG(len);

    set_ok = 0;
    snmp_ifindextonetif(od->id_inst_ptr[1], &netif);
    id = (u8_t)od->id_inst_ptr[0];

    switch (id) {
        case 7: /* ifAdminStatus */
        {
            s32_t *sint_ptr = (s32_t *)value;

            if (*sint_ptr == 1 || *sint_ptr == 2) {
                set_ok = 1;
            }
        } break;
        default:
            break;
    }

    return set_ok;
}

/**
 * @brief 写入 ifEntry 的 ifAdminStatus，改变接口管理状态
 *
 * @details 取值为 1 时调用 netif_set_up()，为 2 时调用 netif_set_down()，
 *          其它值不做处理。仅在 SNMP_SAFE_REQUESTS 关闭时编译。
 *
 * @param[in] od    对象定义（id_inst_ptr[0] 为列号，[1] 为 ifIndex）
 * @param[in] len   值长度（未使用）
 * @param[in] value 待写入的值，按 s32_t 解释
 */
static void ifentry_set_value(struct obj_def *od, u16_t len, void *value)
{
    struct netif *netif;
    u8_t          id;
    LWIP_UNUSED_ARG(len);

    snmp_ifindextonetif(od->id_inst_ptr[1], &netif);
    id = (u8_t)od->id_inst_ptr[0];

    switch (id) {
        case 7: /* ifAdminStatus */
        {
            s32_t *sint_ptr = (s32_t *)value;

            if (*sint_ptr == 1) {
                netif_set_up(netif);
            } else if (*sint_ptr == 2) {
                netif_set_down(netif);
            }
        } break;
        default:
            break;
    }
}
#endif /* SNMP_SAFE_REQUESTS */

/**
 * @brief 返回 mib-2.at.atTable.atEntry 各列的对象定义
 *
 * @details 回退到对象名并补上 5 层索引深度，要求 ident_len 为 6
 *          （列号.atIfIndex.atNetAddress）。atIfIndex(1) 为可读写 INTEGER；
 *          atPhysAddress(2) 为可读写 OCTET STRING，长度暂定 6（MAC 地址）；
 *          atNetAddress(3) 为可读写 IpAddress，长度 4。其它列号或索引不完整
 *          时 instance 置为 MIB_OBJECT_NONE。
 *
 * @param[in]  ident_len 子标识个数（含 5 段表索引）
 * @param[in]  ident     指向 列号.atifindex.atnetaddress 的子标识数组
 * @param[out] od        返回的对象定义
 */
static void atentry_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od)
{
    /* return to object name, adding index depth (5) */
    ident_len += 5;
    ident -= 5;

    if (ident_len == 6) {
        od->id_inst_len = ident_len;
        od->id_inst_ptr = ident;

        switch (ident[0]) {
            case 1: /* atIfIndex */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_WRITE;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG);
                od->v_len    = sizeof(s32_t);
                break;

            case 2: /* atPhysAddress */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_WRITE;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OC_STR);
                od->v_len    = 6; /** @todo try to use netif::hwaddr_len */
                break;

            case 3:               /* atNetAddress */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_WRITE;
                od->asn_type = (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_IPADDR);
                od->v_len    = 4;
                break;

            default:
                LWIP_DEBUGF(SNMP_MIB_DEBUG, ("atentry_get_object_def: no such object\n"));
                od->instance = MIB_OBJECT_NONE;
                break;
        }
    } else {
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("atentry_get_object_def: no scalar\n"));
        od->instance = MIB_OBJECT_NONE;
    }
}

/**
 * @brief 读取 atEntry 指定列的值（来自 ARP 表）
 *
 * @details 由索引中的 ifIndex 找到 netif、由 4 段地址还原 IPv4 地址，再用
 *          etharp_find_addr() 在 ARP 表中查找对应表项：找到后 atIfIndex 回写
 *          索引，atPhysAddress 返回表项中的 MAC 地址，atNetAddress 返回表项中
 *          的 IP 地址。未找到表项时不写入任何内容。未启用 LWIP_ARP 时函数体
 *          为空。
 *
 * @param[in]  od    对象定义（[0] 列号，[1] ifIndex，[2..5] IP 地址）
 * @param[in]  len   值缓冲区长度（未使用）
 * @param[out] value 返回值缓冲区
 */
static void atentry_get_value(struct obj_def *od, u16_t len, void *value)
{
#if LWIP_ARP
    u8_t             id;
    struct eth_addr *ethaddr_ret;
    ip_addr_t       *ipaddr_ret;
#endif /* LWIP_ARP */
    ip_addr_t     ip;
    struct netif *netif;

    LWIP_UNUSED_ARG(len);
    LWIP_UNUSED_ARG(value); /* if !LWIP_ARP */

    snmp_ifindextonetif(od->id_inst_ptr[1], &netif);
    snmp_oidtoip(&od->id_inst_ptr[2], &ip);

#if LWIP_ARP /** @todo implement a netif_find_addr */

    if (etharp_find_addr(netif, &ip, &ethaddr_ret, &ipaddr_ret) > -1) {
        LWIP_ASSERT("invalid id", (od->id_inst_ptr[0] >= 0) && (od->id_inst_ptr[0] <= 0xff));
        id = (u8_t)od->id_inst_ptr[0];

        switch (id) {
            case 1: /* atIfIndex */
            {
                s32_t *sint_ptr = (s32_t *)value;
                *sint_ptr       = od->id_inst_ptr[1];
            } break;

            case 2: /* atPhysAddress */
            {
                struct eth_addr *dst = (struct eth_addr *)value;

                *dst                 = *ethaddr_ret;
            } break;

            case 3: /* atNetAddress */
            {
                ip_addr_t *dst = (ip_addr_t *)value;

                *dst           = *ipaddr_ret;
            } break;
            default:
                break;
        }
    }

#endif /* LWIP_ARP */
}

/**
 * @brief 返回 mib-2.ip 组各标量对象的定义
 *
 * @details 回退到对象名并补上实例深度，要求 ident_len 为 2（列号.0）。
 *          ipForwarding(1) 与 ipDefaultTTL(2) 为可读写 INTEGER；
 *          ipReasmTimeout(13) 为只读 INTEGER；3-12、14-19、23 为只读 Counter
 *          （各类收发、重组与分片统计）；其余列号或无实例号时 instance 置为
 *          MIB_OBJECT_NONE。
 *
 * @param[in]  ident_len 子标识个数（含实例号）
 * @param[in]  ident     指向 列号.0 的子标识数组
 * @param[out] od        返回的对象定义
 */
static void ip_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od)
{
    u8_t id;

    /* return to object name, adding index depth (1) */
    ident_len += 1;
    ident -= 1;

    if (ident_len == 2) {
        od->id_inst_len = ident_len;
        od->id_inst_ptr = ident;

        LWIP_ASSERT("invalid id", (ident[0] >= 0) && (ident[0] <= 0xff));
        id = (u8_t)ident[0];
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("get_object_def ip.%" U16_F ".0\n", (u16_t)id));

        switch (id) {
            case 1: /* ipForwarding */
            case 2: /* ipDefaultTTL */
                od->instance = MIB_OBJECT_SCALAR;
                od->access   = MIB_OBJECT_READ_WRITE;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG);
                od->v_len    = sizeof(s32_t);
                break;

            case 3:  /* ipInReceives */
            case 4:  /* ipInHdrErrors */
            case 5:  /* ipInAddrErrors */
            case 6:  /* ipForwDatagrams */
            case 7:  /* ipInUnknownProtos */
            case 8:  /* ipInDiscards */
            case 9:  /* ipInDelivers */
            case 10: /* ipOutRequests */
            case 11: /* ipOutDiscards */
            case 12: /* ipOutNoRoutes */
            case 14: /* ipReasmReqds */
            case 15: /* ipReasmOKs */
            case 16: /* ipReasmFails */
            case 17: /* ipFragOKs */
            case 18: /* ipFragFails */
            case 19: /* ipFragCreates */
            case 23: /* ipRoutingDiscards */
                od->instance = MIB_OBJECT_SCALAR;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_COUNTER);
                od->v_len    = sizeof(u32_t);
                break;

            case 13: /* ipReasmTimeout */
                od->instance = MIB_OBJECT_SCALAR;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG);
                od->v_len    = sizeof(s32_t);
                break;

            default:
                LWIP_DEBUGF(SNMP_MIB_DEBUG, ("ip_get_object_def: no such object\n"));
                od->instance = MIB_OBJECT_NONE;
                break;
        };
    } else {
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("ip_get_object_def: no scalar\n"));
        od->instance = MIB_OBJECT_NONE;
    }
}

/**
 * @brief 读取 mib-2.ip 组各标量对象的值
 *
 * @details ipForwarding(1) 在 IP_FORWARD 打开时返回 1（forwarding），否则返回
 *          2（not-forwarding）；ipDefaultTTL(2) 返回 IP_DEFAULT_TTL；
 *          ipReasmTimeout(13) 在 IP_REASSEMBLY 打开时返回 IP_REASS_MAXAGE，
 *          否则返回 0；其余计数列返回对应的静态计数器（ipinreceives、
 *          ipinhdrerrors、……、iproutingdiscards）。len 未使用。
 *
 * @param[in]  od    对象定义（id_inst_ptr[0] 为列号）
 * @param[in]  len   值缓冲区长度（未使用）
 * @param[out] value 返回值缓冲区
 */
static void ip_get_value(struct obj_def *od, u16_t len, void *value)
{
    u8_t id;

    LWIP_UNUSED_ARG(len);
    LWIP_ASSERT("invalid id", (od->id_inst_ptr[0] >= 0) && (od->id_inst_ptr[0] <= 0xff));
    id = (u8_t)od->id_inst_ptr[0];

    switch (id) {
        case 1: /* ipForwarding */
        {
            s32_t *sint_ptr = (s32_t *)value;
#if IP_FORWARD
            /* forwarding */
            *sint_ptr = 1;
#else
            /* not-forwarding */
            *sint_ptr = 2;
#endif
        } break;

        case 2: /* ipDefaultTTL */
        {
            s32_t *sint_ptr = (s32_t *)value;
            *sint_ptr       = IP_DEFAULT_TTL;
        } break;

        case 3: /* ipInReceives */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = ipinreceives;
        } break;

        case 4: /* ipInHdrErrors */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = ipinhdrerrors;
        } break;

        case 5: /* ipInAddrErrors */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = ipinaddrerrors;
        } break;

        case 6: /* ipForwDatagrams */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = ipforwdatagrams;
        } break;

        case 7: /* ipInUnknownProtos */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = ipinunknownprotos;
        } break;

        case 8: /* ipInDiscards */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = ipindiscards;
        } break;

        case 9: /* ipInDelivers */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = ipindelivers;
        } break;

        case 10: /* ipOutRequests */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = ipoutrequests;
        } break;

        case 11: /* ipOutDiscards */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = ipoutdiscards;
        } break;

        case 12: /* ipOutNoRoutes */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = ipoutnoroutes;
        } break;

        case 13: /* ipReasmTimeout */
        {
            s32_t *sint_ptr = (s32_t *)value;
#if IP_REASSEMBLY
            *sint_ptr = IP_REASS_MAXAGE;
#else
            *sint_ptr = 0;
#endif
        } break;

        case 14: /* ipReasmReqds */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = ipreasmreqds;
        } break;

        case 15: /* ipReasmOKs */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = ipreasmoks;
        } break;

        case 16: /* ipReasmFails */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = ipreasmfails;
        } break;

        case 17: /* ipFragOKs */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = ipfragoks;
        } break;

        case 18: /* ipFragFails */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = ipfragfails;
        } break;

        case 19: /* ipFragCreates */
        {
            u32_t *uint_ptr = (u32_t *)value;
            *uint_ptr       = ipfragcreates;
        } break;

        case 23: /* ipRoutingDiscards */
            /** @todo can lwIP discard routes at all?? hardwire this to 0?? */
            {
                u32_t *uint_ptr = (u32_t *)value;
                *uint_ptr       = iproutingdiscards;
            }
            break;
    };
}

/**
 * @brief 在写入前校验 mib-2.ip 组对象的值
 *
 * @details lwIP 中 ipForwarding 与 ipDefaultTTL 都是硬编码值，因此仅当写入值
 *          与当前硬编码配置一致时才允许：ipForwarding 在 IP_FORWARD 打开时
 *          必须为 1、关闭时必须为 2；ipDefaultTTL 必须等于 IP_DEFAULT_TTL。
 *          值不一致即返回 0（响应 badValue），实际上不会改变任何配置。
 *
 * @param[in] od    对象定义（id_inst_ptr[0] 为列号）
 * @param[in] len   值长度（未使用）
 * @param[in] value 待写入的值，按 s32_t 解释
 *
 * @return 1 允许写入（值未变化）；0 拒绝写入
 */
static u8_t ip_set_test(struct obj_def *od, u16_t len, void *value)
{
    u8_t   id, set_ok;
    s32_t *sint_ptr = (s32_t *)value;

    LWIP_UNUSED_ARG(len);
    set_ok = 0;
    LWIP_ASSERT("invalid id", (od->id_inst_ptr[0] >= 0) && (od->id_inst_ptr[0] <= 0xff));
    id = (u8_t)od->id_inst_ptr[0];

    switch (id) {
        case 1: /* ipForwarding */
#if IP_FORWARD

            /* forwarding */
            if (*sint_ptr == 1)
#else

            /* not-forwarding */
            if (*sint_ptr == 2)
#endif
            {
                set_ok = 1;
            }

            break;

        case 2: /* ipDefaultTTL */
            if (*sint_ptr == IP_DEFAULT_TTL) {
                set_ok = 1;
            }

            break;
    };

    return set_ok;
}

/**
 * @brief 返回 ipAddrTable.ipAddrEntry 各列的对象定义
 *
 * @details 回退到对象名并补上 4 层索引深度，要求 ident_len 为 5
 *          （列号.ipAdEntAddr）。ipAdEntAddr(1) 与 ipAdEntNetMask(3) 为只读
 *          IpAddress，长度 4；ipAdEntIfIndex(2)、ipAdEntBcastAddr(4)、
 *          ipAdEntReasmMaxSize(5) 为只读 INTEGER。其它列号或索引不完整时
 *          instance 置为 MIB_OBJECT_NONE。
 *
 * @param[in]  ident_len 子标识个数（含 4 段地址索引）
 * @param[in]  ident     指向 列号.ipAdEntAddr 的子标识数组
 * @param[out] od        返回的对象定义
 */
static void ip_addrentry_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od)
{
    /* return to object name, adding index depth (4) */
    ident_len += 4;
    ident -= 4;

    if (ident_len == 5) {
        u8_t id;

        od->id_inst_len = ident_len;
        od->id_inst_ptr = ident;

        LWIP_ASSERT("invalid id", (ident[0] >= 0) && (ident[0] <= 0xff));
        id = (u8_t)ident[0];

        switch (id) {
            case 1: /* ipAdEntAddr */
            case 3: /* ipAdEntNetMask */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_IPADDR);
                od->v_len    = 4;
                break;

            case 2: /* ipAdEntIfIndex */
            case 4: /* ipAdEntBcastAddr */
            case 5: /* ipAdEntReasmMaxSize */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG);
                od->v_len    = sizeof(s32_t);
                break;

            default:
                LWIP_DEBUGF(SNMP_MIB_DEBUG, ("ip_addrentry_get_object_def: no such object\n"));
                od->instance = MIB_OBJECT_NONE;
                break;
        }
    } else {
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("ip_addrentry_get_object_def: no scalar\n"));
        od->instance = MIB_OBJECT_NONE;
    }
}

/**
 * @brief 读取 ipAddrEntry 指定列的值
 *
 * @details 由索引还原 IPv4 地址，在 netif_list 中查找 ip_addr 与之相等的接口：
 *          找到后 ipAdEntAddr 返回接口地址，ipAdEntIfIndex 返回接口序号 +1，
 *          ipAdEntNetMask 返回接口掩码，ipAdEntBcastAddr 固定返回
 *          IPADDR_BROADCAST & 1（lwIP 的 netif 中没有可依赖的广播地址），
 *          ipAdEntReasmMaxSize 在 IP_REASSEMBLY 打开时按
 *          IP_HLEN + (IP_REASS_MAX_PBUFS/2)*(PBUF_POOL_BUFSIZE-PBUF_LINK_HLEN-IP_HLEN)
 *          估算，否则返回 0。未找到接口时不写入任何内容。
 *
 * @param[in]  od    对象定义（[0] 列号，[1..4] IP 地址）
 * @param[in]  len   值缓冲区长度（未使用）
 * @param[out] value 返回值缓冲区
 */
static void ip_addrentry_get_value(struct obj_def *od, u16_t len, void *value)
{
    u8_t          id;
    u16_t         ifidx;
    ip_addr_t     ip;
    struct netif *netif = netif_list;

    LWIP_UNUSED_ARG(len);
    snmp_oidtoip(&od->id_inst_ptr[1], &ip);
    ifidx = 0;

    while ((netif != NULL) && !ip_addr_cmp(&ip, &netif->ip_addr)) {
        netif = netif->next;
        ifidx++;
    }

    if (netif != NULL) {
        LWIP_ASSERT("invalid id", (od->id_inst_ptr[0] >= 0) && (od->id_inst_ptr[0] <= 0xff));
        id = (u8_t)od->id_inst_ptr[0];

        switch (id) {
            case 1: /* ipAdEntAddr */
            {
                ip_addr_t *dst = (ip_addr_t *)value;
                *dst           = netif->ip_addr;
            } break;

            case 2: /* ipAdEntIfIndex */
            {
                s32_t *sint_ptr = (s32_t *)value;
                *sint_ptr       = ifidx + 1;
            } break;

            case 3: /* ipAdEntNetMask */
            {
                ip_addr_t *dst = (ip_addr_t *)value;
                *dst           = netif->netmask;
            } break;

            case 4: /* ipAdEntBcastAddr */
            {
                s32_t *sint_ptr = (s32_t *)value;

                /* lwIP oddity, there's no broadcast
                  address in the netif we can rely on */
                *sint_ptr       = IPADDR_BROADCAST & 1;
            } break;

            case 5: /* ipAdEntReasmMaxSize */
            {
                s32_t *sint_ptr = (s32_t *)value;
#if IP_REASSEMBLY
                /* @todo The theoretical maximum is IP_REASS_MAX_PBUFS * size of the pbufs,
                 * but only if receiving one fragmented packet at a time.
                 * The current solution is to calculate for 2 simultaneous packets...
                 */
                *sint_ptr = (IP_HLEN + ((IP_REASS_MAX_PBUFS / 2) * (PBUF_POOL_BUFSIZE - PBUF_LINK_HLEN - IP_HLEN)));
#else
                /** @todo returning MTU would be a bad thing and
                   returning a wild guess like '576' isn't good either */
                *sint_ptr = 0;
#endif
            } break;
        }
    }
}

/**
 * @brief 返回 ipRouteTable.ipRouteEntry 各列的对象定义
 *
 * @details 回退到对象名并补上 4 层索引深度，要求 ident_len 为 5
 *          （列号.ipRouteDest）。ipRouteDest(1)、ipRouteNextHop(7)、
 *          ipRouteMask(11) 为可读写 IpAddress；ipRouteIfIndex(2)、
 *          ipRouteMetric1-4(3-6)、ipRouteType(8)、ipRouteAge(10)、
 *          ipRouteMetric5(12) 为可读写 INTEGER；ipRouteProto(9) 为只读
 *          INTEGER；ipRouteInfo(13) 为只读 OID，值为 zeroDotZero。
 *
 * @param[in]  ident_len 子标识个数（含 4 段目的地址索引）
 * @param[in]  ident     指向 列号.ipRouteDest 的子标识数组
 * @param[out] od        返回的对象定义
 */
static void ip_rteentry_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od)
{
    u8_t id;

    /* return to object name, adding index depth (4) */
    ident_len += 4;
    ident -= 4;

    if (ident_len == 5) {
        od->id_inst_len = ident_len;
        od->id_inst_ptr = ident;

        LWIP_ASSERT("invalid id", (ident[0] >= 0) && (ident[0] <= 0xff));
        id = (u8_t)ident[0];

        switch (id) {
            case 1:  /* ipRouteDest */
            case 7:  /* ipRouteNextHop */
            case 11: /* ipRouteMask */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_WRITE;
                od->asn_type = (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_IPADDR);
                od->v_len    = 4;
                break;

            case 2:  /* ipRouteIfIndex */
            case 3:  /* ipRouteMetric1 */
            case 4:  /* ipRouteMetric2 */
            case 5:  /* ipRouteMetric3 */
            case 6:  /* ipRouteMetric4 */
            case 8:  /* ipRouteType */
            case 10: /* ipRouteAge */
            case 12: /* ipRouteMetric5 */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_WRITE;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG);
                od->v_len    = sizeof(s32_t);
                break;

            case 9: /* ipRouteProto */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG);
                od->v_len    = sizeof(s32_t);
                break;

            case 13: /* ipRouteInfo */
                /** @note returning zeroDotZero (0.0) no routing protocol specific MIB */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OBJ_ID);
                od->v_len    = iprouteinfo.len * sizeof(s32_t);
                break;

            default:
                LWIP_DEBUGF(SNMP_MIB_DEBUG, ("ip_rteentry_get_object_def: no such object\n"));
                od->instance = MIB_OBJECT_NONE;
                break;
        }
    } else {
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("ip_rteentry_get_object_def: no scalar\n"));
        od->instance = MIB_OBJECT_NONE;
    }
}

/**
 * @brief 读取 ipRouteEntry 指定列的值
 *
 * @details 由索引还原目的地址：目的地址为 0.0.0.0 时使用 netif_default
 *          （lwIP 的默认路由），否则在 netif_list 中按网络地址匹配接口。
 *          找到接口后：ipRouteDest 对默认路由返回 0.0.0.0、其它返回接口的
 *          网络地址；ipRouteIfIndex 返回接口序号；ipRouteMetric1 默认路由为 1、
 *          其它为 0；ipRouteMetric2-4 与 5 未使用，固定返回 -1；
 *          ipRouteNextHop 默认路由返回网关、其它返回接口地址；ipRouteType
 *          默认路由为 4（indirect）、其它为 3（direct）；ipRouteProto 固定为
 *          2（local）；ipRouteAge 暂固定为 0；ipRouteMask 默认路由为 0.0.0.0、
 *          其它返回接口掩码；ipRouteInfo 返回 zeroDotZero。
 *
 * @param[in]  od    对象定义（[0] 列号，[1..4] 目的地址）
 * @param[in]  len   值缓冲区长度（用于计算 OID 拷贝个数）
 * @param[out] value 返回值缓冲区
 *
 * @note lwIP 的 IP 路由实际使用 netif_list 中的网络地址，找不到时退回
 *       netif_default，因此本表只反映接口级路由。
 */
static void ip_rteentry_get_value(struct obj_def *od, u16_t len, void *value)
{
    struct netif *netif;
    ip_addr_t     dest;
    s32_t        *ident;
    u8_t          id;

    ident = od->id_inst_ptr;
    snmp_oidtoip(&ident[1], &dest);

    if (ip_addr_isany(&dest)) {
        /* ip_route() uses default netif for default route */
        netif = netif_default;
    } else {
        /* not using ip_route(), need exact match! */
        netif = netif_list;

        while ((netif != NULL) && !ip_addr_netcmp(&dest, &(netif->ip_addr), &(netif->netmask))) {
            netif = netif->next;
        }
    }

    if (netif != NULL) {
        LWIP_ASSERT("invalid id", (ident[0] >= 0) && (ident[0] <= 0xff));
        id = (u8_t)ident[0];

        switch (id) {
            case 1: /* ipRouteDest */
            {
                ip_addr_t *dst = (ip_addr_t *)value;

                if (ip_addr_isany(&dest)) {
                    /* default rte has 0.0.0.0 dest */
                    ip_addr_set_zero(dst);
                } else {
                    /* netifs have netaddress dest */
                    ip_addr_get_network(dst, &netif->ip_addr, &netif->netmask);
                }
            } break;

            case 2: /* ipRouteIfIndex */
            {
                s32_t *sint_ptr = (s32_t *)value;

                snmp_netiftoifindex(netif, sint_ptr);
            } break;

            case 3: /* ipRouteMetric1 */
            {
                s32_t *sint_ptr = (s32_t *)value;

                if (ip_addr_isany(&dest)) {
                    /* default rte has metric 1 */
                    *sint_ptr = 1;
                } else {
                    /* other rtes have metric 0 */
                    *sint_ptr = 0;
                }
            } break;

            case 4:  /* ipRouteMetric2 */
            case 5:  /* ipRouteMetric3 */
            case 6:  /* ipRouteMetric4 */
            case 12: /* ipRouteMetric5 */
            {
                s32_t *sint_ptr = (s32_t *)value;
                /* not used */
                *sint_ptr       = -1;
            } break;

            case 7: /* ipRouteNextHop */
            {
                ip_addr_t *dst = (ip_addr_t *)value;

                if (ip_addr_isany(&dest)) {
                    /* default rte: gateway */
                    *dst = netif->gw;
                } else {
                    /* other rtes: netif ip_addr  */
                    *dst = netif->ip_addr;
                }
            } break;

            case 8: /* ipRouteType */
            {
                s32_t *sint_ptr = (s32_t *)value;

                if (ip_addr_isany(&dest)) {
                    /* default rte is indirect */
                    *sint_ptr = 4;
                } else {
                    /* other rtes are direct */
                    *sint_ptr = 3;
                }
            } break;

            case 9: /* ipRouteProto */
            {
                s32_t *sint_ptr = (s32_t *)value;
                /* locally defined routes */
                *sint_ptr       = 2;
            } break;

            case 10: /* ipRouteAge */
            {
                s32_t *sint_ptr = (s32_t *)value;
                /** @todo (sysuptime - timestamp last change) / 100
                    @see snmp_insert_iprteidx_tree() */
                *sint_ptr       = 0;
            } break;

            case 11: /* ipRouteMask */
            {
                ip_addr_t *dst = (ip_addr_t *)value;

                if (ip_addr_isany(&dest)) {
                    /* default rte use 0.0.0.0 mask */
                    ip_addr_set_zero(dst);
                } else {
                    /* other rtes use netmask */
                    *dst = netif->netmask;
                }
            } break;

            case 13: /* ipRouteInfo */
                objectidncpy((s32_t *)value, (s32_t *)iprouteinfo.id, (u8_t)(len / sizeof(s32_t)));
                break;
            default:
                break;
        }
    }
}

/**
 * @brief 返回 ipNetToMediaTable.ipNetToMediaEntry 各列的对象定义
 *
 * @details 回退到对象名并补上 5 层索引深度，要求 ident_len 为 6
 *          （列号.ipNetToMediaIfIndex.ipNetToMediaNetAddress）。
 *          ipNetToMediaIfIndex(1) 与 ipNetToMediaType(4) 为可读写 INTEGER；
 *          ipNetToMediaPhysAddress(2) 为可读写 OCTET STRING，长度暂定 6；
 *          ipNetToMediaNetAddress(3) 为可读写 IpAddress，长度 4。
 *
 * @param[in]  ident_len 子标识个数（含 5 段表索引）
 * @param[in]  ident     指向 列号.ifIndex.地址 的子标识数组
 * @param[out] od        返回的对象定义
 */
static void ip_ntomentry_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od)
{
    /* return to object name, adding index depth (5) */
    ident_len += 5;
    ident -= 5;

    if (ident_len == 6) {
        u8_t id;

        od->id_inst_len = ident_len;
        od->id_inst_ptr = ident;

        LWIP_ASSERT("invalid id", (ident[0] >= 0) && (ident[0] <= 0xff));
        id = (u8_t)ident[0];

        switch (id) {
            case 1: /* ipNetToMediaIfIndex */
            case 4: /* ipNetToMediaType */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_WRITE;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG);
                od->v_len    = sizeof(s32_t);
                break;

            case 2: /* ipNetToMediaPhysAddress */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_WRITE;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_OC_STR);
                od->v_len    = 6; /** @todo try to use netif::hwaddr_len */
                break;

            case 3:               /* ipNetToMediaNetAddress */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_WRITE;
                od->asn_type = (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_IPADDR);
                od->v_len    = 4;
                break;

            default:
                LWIP_DEBUGF(SNMP_MIB_DEBUG, ("ip_ntomentry_get_object_def: no such object\n"));
                od->instance = MIB_OBJECT_NONE;
                break;
        }
    } else {
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("ip_ntomentry_get_object_def: no scalar\n"));
        od->instance = MIB_OBJECT_NONE;
    }
}

/**
 * @brief 读取 ipNetToMediaEntry 指定列的值（来自 ARP 表）
 *
 * @details 由索引找到 netif 并还原 IPv4 地址，用 etharp_find_addr() 查询
 *          ARP 表：命中后 ipNetToMediaIfIndex 回写索引，
 *          ipNetToMediaPhysAddress 返回 MAC 地址，ipNetToMediaNetAddress 返回
 *          IP 地址，ipNetToMediaType 固定返回 3（dynamic）。未命中时不写入。
 *          未启用 LWIP_ARP 时函数体为空。
 *
 * @param[in]  od    对象定义（[0] 列号，[1] ifIndex，[2..5] IP 地址）
 * @param[in]  len   值缓冲区长度（未使用）
 * @param[out] value 返回值缓冲区
 */
static void ip_ntomentry_get_value(struct obj_def *od, u16_t len, void *value)
{
#if LWIP_ARP
    u8_t             id;
    struct eth_addr *ethaddr_ret;
    ip_addr_t       *ipaddr_ret;
#endif /* LWIP_ARP */
    ip_addr_t     ip;
    struct netif *netif;

    LWIP_UNUSED_ARG(len);
    LWIP_UNUSED_ARG(value); /* if !LWIP_ARP */

    snmp_ifindextonetif(od->id_inst_ptr[1], &netif);
    snmp_oidtoip(&od->id_inst_ptr[2], &ip);

#if LWIP_ARP /** @todo implement a netif_find_addr */

    if (etharp_find_addr(netif, &ip, &ethaddr_ret, &ipaddr_ret) > -1) {
        LWIP_ASSERT("invalid id", (od->id_inst_ptr[0] >= 0) && (od->id_inst_ptr[0] <= 0xff));
        id = (u8_t)od->id_inst_ptr[0];

        switch (id) {
            case 1: /* ipNetToMediaIfIndex */
            {
                s32_t *sint_ptr = (s32_t *)value;
                *sint_ptr       = od->id_inst_ptr[1];
            } break;

            case 2: /* ipNetToMediaPhysAddress */
            {
                struct eth_addr *dst = (struct eth_addr *)value;

                *dst                 = *ethaddr_ret;
            } break;

            case 3: /* ipNetToMediaNetAddress */
            {
                ip_addr_t *dst = (ip_addr_t *)value;

                *dst           = *ipaddr_ret;
            } break;

            case 4: /* ipNetToMediaType */
            {
                s32_t *sint_ptr = (s32_t *)value;
                /* dynamic (?) */
                *sint_ptr       = 3;
            } break;
            default:
                break;
        }
    }

#endif /* LWIP_ARP */
}

/**
 * @brief 返回 mib-2.icmp 组标量对象的定义
 *
 * @details 回退到对象名并补上实例深度，要求 ident_len 为 2 且列号在 1..26
 *          之间（icmpInMsgs 到 icmpOutAddrMaskReps）；满足时统一定义为只读
 *          Counter 标量，值长度 sizeof(u32_t)，否则 instance 置为
 *          MIB_OBJECT_NONE。
 *
 * @param[in]  ident_len 子标识个数（含实例号）
 * @param[in]  ident     指向 列号.0 的子标识数组
 * @param[out] od        返回的对象定义
 */
static void icmp_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od)
{
    /* return to object name, adding index depth (1) */
    ident_len += 1;
    ident -= 1;

    if ((ident_len == 2) && (ident[0] > 0) && (ident[0] < 27)) {
        od->id_inst_len = ident_len;
        od->id_inst_ptr = ident;

        od->instance    = MIB_OBJECT_SCALAR;
        od->access      = MIB_OBJECT_READ_ONLY;
        od->asn_type    = (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_COUNTER);
        od->v_len       = sizeof(u32_t);
    } else {
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("icmp_get_object_def: no scalar\n"));
        od->instance = MIB_OBJECT_NONE;
    }
}

/**
 * @brief 读取 mib-2.icmp 组各计数器
 *
 * @details 按列号 1..26 把对应的入方向/出方向 ICMP 统计量（icmpinmsgs、
 *          icmpinerrors、……、icmpoutaddrmaskreps）写入 value，列号与对象的
 *          对应关系与 icmp_ids[] 一致；未知列号不写入。
 *
 * @param[in]  od    对象定义（id_inst_ptr[0] 为列号）
 * @param[in]  len   值缓冲区长度（未使用）
 * @param[out] value 返回值缓冲区，写入 u32_t 计数
 */
static void icmp_get_value(struct obj_def *od, u16_t len, void *value)
{
    u32_t *uint_ptr = (u32_t *)value;
    u8_t   id;

    LWIP_UNUSED_ARG(len);
    LWIP_ASSERT("invalid id", (od->id_inst_ptr[0] >= 0) && (od->id_inst_ptr[0] <= 0xff));
    id = (u8_t)od->id_inst_ptr[0];

    switch (id) {
        case 1: /* icmpInMsgs */
            *uint_ptr = icmpinmsgs;
            break;

        case 2: /* icmpInErrors */
            *uint_ptr = icmpinerrors;
            break;

        case 3: /* icmpInDestUnreachs */
            *uint_ptr = icmpindestunreachs;
            break;

        case 4: /* icmpInTimeExcds */
            *uint_ptr = icmpintimeexcds;
            break;

        case 5: /* icmpInParmProbs */
            *uint_ptr = icmpinparmprobs;
            break;

        case 6: /* icmpInSrcQuenchs */
            *uint_ptr = icmpinsrcquenchs;
            break;

        case 7: /* icmpInRedirects */
            *uint_ptr = icmpinredirects;
            break;

        case 8: /* icmpInEchos */
            *uint_ptr = icmpinechos;
            break;

        case 9: /* icmpInEchoReps */
            *uint_ptr = icmpinechoreps;
            break;

        case 10: /* icmpInTimestamps */
            *uint_ptr = icmpintimestamps;
            break;

        case 11: /* icmpInTimestampReps */
            *uint_ptr = icmpintimestampreps;
            break;

        case 12: /* icmpInAddrMasks */
            *uint_ptr = icmpinaddrmasks;
            break;

        case 13: /* icmpInAddrMaskReps */
            *uint_ptr = icmpinaddrmaskreps;
            break;

        case 14: /* icmpOutMsgs */
            *uint_ptr = icmpoutmsgs;
            break;

        case 15: /* icmpOutErrors */
            *uint_ptr = icmpouterrors;
            break;

        case 16: /* icmpOutDestUnreachs */
            *uint_ptr = icmpoutdestunreachs;
            break;

        case 17: /* icmpOutTimeExcds */
            *uint_ptr = icmpouttimeexcds;
            break;

        case 18: /* icmpOutParmProbs */
            *uint_ptr = icmpoutparmprobs;
            break;

        case 19: /* icmpOutSrcQuenchs */
            *uint_ptr = icmpoutsrcquenchs;
            break;

        case 20: /* icmpOutRedirects */
            *uint_ptr = icmpoutredirects;
            break;

        case 21: /* icmpOutEchos */
            *uint_ptr = icmpoutechos;
            break;

        case 22: /* icmpOutEchoReps */
            *uint_ptr = icmpoutechoreps;
            break;

        case 23: /* icmpOutTimestamps */
            *uint_ptr = icmpouttimestamps;
            break;

        case 24: /* icmpOutTimestampReps */
            *uint_ptr = icmpouttimestampreps;
            break;

        case 25: /* icmpOutAddrMasks */
            *uint_ptr = icmpoutaddrmasks;
            break;

        case 26: /* icmpOutAddrMaskReps */
            *uint_ptr = icmpoutaddrmaskreps;
            break;
        default:
            break;
    }
}

#if LWIP_TCP
/**
 * @brief 返回 mib-2.tcp 组各标量对象的定义
 *
 * @details 回退到对象名并补上实例深度，要求 ident_len 为 2（列号.0）。
 *          tcpRtoAlgorithm(1)、tcpRtoMin(2)、tcpRtoMax(3)、tcpMaxConn(4) 为
 *          只读 INTEGER；5-8、10-12、14、15 为只读 Counter；tcpCurrEstab(9)
 *          为只读 Gauge（对象实例类型写成 MIB_OBJECT_TAB）。其它列号或无
 *          实例号时 instance 置为 MIB_OBJECT_NONE。
 *
 * @param[in]  ident_len 子标识个数（含实例号）
 * @param[in]  ident     指向 列号.0 的子标识数组
 * @param[out] od        返回的对象定义
 */
static void tcp_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od)
{
    u8_t id;

    /* return to object name, adding index depth (1) */
    ident_len += 1;
    ident -= 1;

    if (ident_len == 2) {
        od->id_inst_len = ident_len;
        od->id_inst_ptr = ident;

        LWIP_ASSERT("invalid id", (ident[0] >= 0) && (ident[0] <= 0xff));
        id = (u8_t)ident[0];
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("get_object_def tcp.%" U16_F ".0\n", (u16_t)id));

        switch (id) {
            case 1: /* tcpRtoAlgorithm */
            case 2: /* tcpRtoMin */
            case 3: /* tcpRtoMax */
            case 4: /* tcpMaxConn */
                od->instance = MIB_OBJECT_SCALAR;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG);
                od->v_len    = sizeof(s32_t);
                break;

            case 5:  /* tcpActiveOpens */
            case 6:  /* tcpPassiveOpens */
            case 7:  /* tcpAttemptFails */
            case 8:  /* tcpEstabResets */
            case 10: /* tcpInSegs */
            case 11: /* tcpOutSegs */
            case 12: /* tcpRetransSegs */
            case 14: /* tcpInErrs */
            case 15: /* tcpOutRsts */
                od->instance = MIB_OBJECT_SCALAR;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_COUNTER);
                od->v_len    = sizeof(u32_t);
                break;

            case 9: /* tcpCurrEstab */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_GAUGE);
                od->v_len    = sizeof(u32_t);
                break;

            default:
                LWIP_DEBUGF(SNMP_MIB_DEBUG, ("tcp_get_object_def: no such object\n"));
                od->instance = MIB_OBJECT_NONE;
                break;
        };
    } else {
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("tcp_get_object_def: no scalar\n"));
        od->instance = MIB_OBJECT_NONE;
    }
}

/**
 * @brief 读取 mib-2.tcp 组各标量对象的值
 *
 * @details tcpRtoAlgorithm 固定返回 4（vanj）；tcpRtoMin 与 tcpRtoMax 尚无
 *          实际计算，分别返回估计值 1000 与 60000；tcpMaxConn 返回
 *          MEMP_NUM_TCP_PCB；tcpCurrEstab 遍历 tcp_active_pcbs，统计处于
 *          ESTABLISHED 或 CLOSE_WAIT 状态的连接数；其余列返回对应的静态
 *          计数器（tcpactiveopens、……、tcpoutrsts）。
 *
 * @param[in]  od    对象定义（id_inst_ptr[0] 为列号）
 * @param[in]  len   值缓冲区长度（未使用）
 * @param[out] value 返回值缓冲区
 */
static void tcp_get_value(struct obj_def *od, u16_t len, void *value)
{
    u32_t *uint_ptr = (u32_t *)value;
    s32_t *sint_ptr = (s32_t *)value;
    u8_t   id;

    LWIP_UNUSED_ARG(len);
    LWIP_ASSERT("invalid id", (od->id_inst_ptr[0] >= 0) && (od->id_inst_ptr[0] <= 0xff));
    id = (u8_t)od->id_inst_ptr[0];

    switch (id) {
        case 1: /* tcpRtoAlgorithm, vanj(4) */
            *sint_ptr = 4;
            break;

        case 2: /* tcpRtoMin */
            /* @todo not the actual value, a guess,
                needs to be calculated */
            *sint_ptr = 1000;
            break;

        case 3: /* tcpRtoMax */
            /* @todo not the actual value, a guess,
               needs to be calculated */
            *sint_ptr = 60000;
            break;

        case 4: /* tcpMaxConn */
            *sint_ptr = MEMP_NUM_TCP_PCB;
            break;

        case 5: /* tcpActiveOpens */
            *uint_ptr = tcpactiveopens;
            break;

        case 6: /* tcpPassiveOpens */
            *uint_ptr = tcppassiveopens;
            break;

        case 7: /* tcpAttemptFails */
            *uint_ptr = tcpattemptfails;
            break;

        case 8: /* tcpEstabResets */
            *uint_ptr = tcpestabresets;
            break;

        case 9: /* tcpCurrEstab */
        {
            u16_t           tcpcurrestab = 0;
            struct tcp_pcb *pcb          = tcp_active_pcbs;

            while (pcb != NULL) {
                if ((pcb->state == ESTABLISHED) || (pcb->state == CLOSE_WAIT)) {
                    tcpcurrestab++;
                }

                pcb = pcb->next;
            }

            *uint_ptr = tcpcurrestab;
        } break;

        case 10: /* tcpInSegs */
            *uint_ptr = tcpinsegs;
            break;

        case 11: /* tcpOutSegs */
            *uint_ptr = tcpoutsegs;
            break;

        case 12: /* tcpRetransSegs */
            *uint_ptr = tcpretranssegs;
            break;

        case 14: /* tcpInErrs */
            *uint_ptr = tcpinerrs;
            break;

        case 15: /* tcpOutRsts */
            *uint_ptr = tcpoutrsts;
            break;
        default:
            break;
    }
}
#ifdef THIS_SEEMS_UNUSED

/**
 * @brief 返回 tcpConnTable.tcpConnEntry 各列的对象定义（当前未启用）
 *
 * @details 回退到对象名并补上 10 层索引深度，要求 ident_len 为 11；
 *          tcpConnState(1) 为可读写 INTEGER，tcpConnLocalAddress(2) 与
 *          tcpConnRemAddress(4) 为只读 IpAddress，tcpConnLocalPort(3) 与
 *          tcpConnRemPort(5) 为只读 INTEGER。该函数被 THIS_SEEMS_UNUSED 包裹，
 *          当前不参与编译。
 *
 * @param[in]  ident_len 子标识个数（含 10 段连接索引）
 * @param[in]  ident     指向 列号.连接四元组 的子标识数组
 * @param[out] od        返回的对象定义
 */
static void tcpconnentry_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od)
{
    /* return to object name, adding index depth (10) */
    ident_len += 10;
    ident -= 10;

    if (ident_len == 11) {
        u8_t id;

        od->id_inst_len = ident_len;
        od->id_inst_ptr = ident;

        id              = ident[0];
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("get_object_def tcp.%" U16_F ".0\n", (u16_t)id));

        switch (id) {
            case 1: /* tcpConnState */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_WRITE;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG);
                od->v_len    = sizeof(s32_t);
                break;

            case 2: /* tcpConnLocalAddress */
            case 4: /* tcpConnRemAddress */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_IPADDR);
                od->v_len    = 4;
                break;

            case 3: /* tcpConnLocalPort */
            case 5: /* tcpConnRemPort */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG);
                od->v_len    = sizeof(s32_t);
                break;

            default:
                LWIP_DEBUGF(SNMP_MIB_DEBUG, ("tcpconnentry_get_object_def: no such object\n"));
                od->instance = MIB_OBJECT_NONE;
                break;
        };
    } else {
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("tcpconnentry_get_object_def: no such object\n"));
        od->instance = MIB_OBJECT_NONE;
    }
}

/**
 * @brief 读取 tcpConnEntry 指定列的值（占位实现，当前未启用）
 *
 * @details 仅从索引中解析出本地/远端地址与端口（lip、lport、rip、rport），
 *          尚未实现 PCB 匹配，因此不会向 value 写入任何内容。
 *          该函数被 THIS_SEEMS_UNUSED 包裹，当前不参与编译。
 *
 * @param[in]  od    对象定义（id_inst_ptr 为 10 段连接索引）
 * @param[in]  len   值缓冲区长度（未使用）
 * @param[out] value 返回值缓冲区（未写入）
 */
static void tcpconnentry_get_value(struct obj_def *od, u16_t len, void *value)
{
    ip_addr_t lip, rip;
    u16_t     lport, rport;
    s32_t    *ident;

    ident = od->id_inst_ptr;
    snmp_oidtoip(&ident[1], &lip);
    lport = ident[5];
    snmp_oidtoip(&ident[6], &rip);
    rport = ident[10];

    /** @todo find matching PCB */
}
#endif /* if 0 */
#endif

/**
 * @brief 返回 mib-2.udp 组标量对象的定义
 *
 * @details 回退到对象名并补上实例深度，要求 ident_len 为 2 且列号在 1..5
 *          之间；满足时统一定义为只读 Counter 标量，值长度 sizeof(u32_t)
 *          （udpTable(5) 由表节点自行处理），否则 instance 置为
 *          MIB_OBJECT_NONE。
 *
 * @param[in]  ident_len 子标识个数（含实例号）
 * @param[in]  ident     指向 列号.0 的子标识数组
 * @param[out] od        返回的对象定义
 */
static void udp_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od)
{
    /* return to object name, adding index depth (1) */
    ident_len += 1;
    ident -= 1;

    if ((ident_len == 2) && (ident[0] > 0) && (ident[0] < 6)) {
        od->id_inst_len = ident_len;
        od->id_inst_ptr = ident;

        od->instance    = MIB_OBJECT_SCALAR;
        od->access      = MIB_OBJECT_READ_ONLY;
        od->asn_type    = (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_COUNTER);
        od->v_len       = sizeof(u32_t);
    } else {
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("udp_get_object_def: no scalar\n"));
        od->instance = MIB_OBJECT_NONE;
    }
}

/**
 * @brief 读取 mib-2.udp 组的四个计数器
 *
 * @details 列号 1..4 分别返回 udpindatagrams、udpnoports、udpinerrors、
 *          udpoutdatagrams；udpTable(5) 不在此处理，未知列号不写入。
 *
 * @param[in]  od    对象定义（id_inst_ptr[0] 为列号）
 * @param[in]  len   值缓冲区长度（未使用）
 * @param[out] value 返回值缓冲区，写入 u32_t 计数
 */
static void udp_get_value(struct obj_def *od, u16_t len, void *value)
{
    u32_t *uint_ptr = (u32_t *)value;
    u8_t   id;

    LWIP_UNUSED_ARG(len);
    LWIP_ASSERT("invalid id", (od->id_inst_ptr[0] >= 0) && (od->id_inst_ptr[0] <= 0xff));
    id = (u8_t)od->id_inst_ptr[0];

    switch (id) {
        case 1: /* udpInDatagrams */
            *uint_ptr = udpindatagrams;
            break;

        case 2: /* udpNoPorts */
            *uint_ptr = udpnoports;
            break;

        case 3: /* udpInErrors */
            *uint_ptr = udpinerrors;
            break;

        case 4: /* udpOutDatagrams */
            *uint_ptr = udpoutdatagrams;
            break;
        default:
            break;
    }
}

/**
 * @brief 返回 udpTable.udpEntry 各列的对象定义
 *
 * @details 回退到对象名并补上 5 层索引深度，要求 ident_len 为 6
 *          （列号.udpLocalAddress.udpLocalPort）。udpLocalAddress(1) 为只读
 *          IpAddress，长度 4；udpLocalPort(2) 为只读 INTEGER。其它列号或索引
 *          不完整时 instance 置为 MIB_OBJECT_NONE。
 *
 * @param[in]  ident_len 子标识个数（含 5 段表索引）
 * @param[in]  ident     指向 列号.本地地址.本地端口 的子标识数组
 * @param[out] od        返回的对象定义
 */
static void udpentry_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od)
{
    /* return to object name, adding index depth (5) */
    ident_len += 5;
    ident -= 5;

    if (ident_len == 6) {
        od->id_inst_len = ident_len;
        od->id_inst_ptr = ident;

        switch (ident[0]) {
            case 1: /* udpLocalAddress */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_IPADDR);
                od->v_len    = 4;
                break;

            case 2: /* udpLocalPort */
                od->instance = MIB_OBJECT_TAB;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG);
                od->v_len    = sizeof(s32_t);
                break;

            default:
                LWIP_DEBUGF(SNMP_MIB_DEBUG, ("udpentry_get_object_def: no such object\n"));
                od->instance = MIB_OBJECT_NONE;
                break;
        }
    } else {
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("udpentry_get_object_def: no scalar\n"));
        od->instance = MIB_OBJECT_NONE;
    }
}

/**
 * @brief 读取 udpEntry 指定列的值
 *
 * @details 由索引还原本地地址与本地端口，在 udp_pcbs 链表中查找两者都匹配的
 *          pcb：找到后 udpLocalAddress 返回 pcb->local_ip，udpLocalPort 返回
 *          pcb->local_port。未找到对应 pcb 时不写入任何内容。
 *
 * @param[in]  od    对象定义（[0] 列号，[1..4] 本地地址，[5] 本地端口）
 * @param[in]  len   值缓冲区长度（未使用）
 * @param[out] value 返回值缓冲区
 */
static void udpentry_get_value(struct obj_def *od, u16_t len, void *value)
{
    u8_t            id;
    struct udp_pcb *pcb;
    ip_addr_t       ip;
    u16_t           port;

    LWIP_UNUSED_ARG(len);
    snmp_oidtoip(&od->id_inst_ptr[1], &ip);
    LWIP_ASSERT("invalid port", (od->id_inst_ptr[5] >= 0) && (od->id_inst_ptr[5] <= 0xffff));
    port = (u16_t)od->id_inst_ptr[5];

    pcb  = udp_pcbs;

    while ((pcb != NULL) && !(ip_addr_cmp(&pcb->local_ip, &ip) && (pcb->local_port == port))) {
        pcb = pcb->next;
    }

    if (pcb != NULL) {
        LWIP_ASSERT("invalid id", (od->id_inst_ptr[0] >= 0) && (od->id_inst_ptr[0] <= 0xff));
        id = (u8_t)od->id_inst_ptr[0];

        switch (id) {
            case 1: /* udpLocalAddress */
            {
                ip_addr_t *dst = (ip_addr_t *)value;
                *dst           = pcb->local_ip;
            } break;

            case 2: /* udpLocalPort */
            {
                s32_t *sint_ptr = (s32_t *)value;
                *sint_ptr       = pcb->local_port;
            } break;
            default:
                break;
        }
    }
}

/**
 * @brief 返回 mib-2.snmp 组各对象的定义
 *
 * @details 回退到对象名并补上实例深度，要求 ident_len 为 2（列号.0）。
 *          除 snmpEnableAuthenTraps(30) 以外的已实现列（1-6、8-22、24-29）
 *          均为只读 Counter；snmpEnableAuthenTraps(30) 为可读写 INTEGER。
 *          其它列号或无实例号时 instance 置为 MIB_OBJECT_NONE。
 *
 * @param[in]  ident_len 子标识个数（含实例号）
 * @param[in]  ident     指向 列号.0 的子标识数组
 * @param[out] od        返回的对象定义
 */
static void snmp_get_object_def(u8_t ident_len, s32_t *ident, struct obj_def *od)
{
    /* return to object name, adding index depth (1) */
    ident_len += 1;
    ident -= 1;

    if (ident_len == 2) {
        u8_t id;

        od->id_inst_len = ident_len;
        od->id_inst_ptr = ident;

        LWIP_ASSERT("invalid id", (ident[0] >= 0) && (ident[0] <= 0xff));
        id = (u8_t)ident[0];

        switch (id) {
            case 1:  /* snmpInPkts */
            case 2:  /* snmpOutPkts */
            case 3:  /* snmpInBadVersions */
            case 4:  /* snmpInBadCommunityNames */
            case 5:  /* snmpInBadCommunityUses */
            case 6:  /* snmpInASNParseErrs */
            case 8:  /* snmpInTooBigs */
            case 9:  /* snmpInNoSuchNames */
            case 10: /* snmpInBadValues */
            case 11: /* snmpInReadOnlys */
            case 12: /* snmpInGenErrs */
            case 13: /* snmpInTotalReqVars */
            case 14: /* snmpInTotalSetVars */
            case 15: /* snmpInGetRequests */
            case 16: /* snmpInGetNexts */
            case 17: /* snmpInSetRequests */
            case 18: /* snmpInGetResponses */
            case 19: /* snmpInTraps */
            case 20: /* snmpOutTooBigs */
            case 21: /* snmpOutNoSuchNames */
            case 22: /* snmpOutBadValues */
            case 24: /* snmpOutGenErrs */
            case 25: /* snmpOutGetRequests */
            case 26: /* snmpOutGetNexts */
            case 27: /* snmpOutSetRequests */
            case 28: /* snmpOutGetResponses */
            case 29: /* snmpOutTraps */
                od->instance = MIB_OBJECT_SCALAR;
                od->access   = MIB_OBJECT_READ_ONLY;
                od->asn_type = (SNMP_ASN1_APPLIC | SNMP_ASN1_PRIMIT | SNMP_ASN1_COUNTER);
                od->v_len    = sizeof(u32_t);
                break;

            case 30: /* snmpEnableAuthenTraps */
                od->instance = MIB_OBJECT_SCALAR;
                od->access   = MIB_OBJECT_READ_WRITE;
                od->asn_type = (SNMP_ASN1_UNIV | SNMP_ASN1_PRIMIT | SNMP_ASN1_INTEG);
                od->v_len    = sizeof(s32_t);
                break;

            default:
                LWIP_DEBUGF(SNMP_MIB_DEBUG, ("snmp_get_object_def: no such object\n"));
                od->instance = MIB_OBJECT_NONE;
                break;
        };
    } else {
        LWIP_DEBUGF(SNMP_MIB_DEBUG, ("snmp_get_object_def: no scalar\n"));
        od->instance = MIB_OBJECT_NONE;
    }
}

/**
 * @brief 读取 mib-2.snmp 组各对象的值
 *
 * @details 按列号 1-6、8-22、24-29 返回对应的 SNMP 收发与错误统计计数器
 *          （snmpinpkts、snmpoutpkts、……、snmpouttraps）；列号 30 返回
 *          snmpenableauthentraps_ptr 指向的当前值（1 启用、2 禁用）。未知列号
 *          不写入。
 *
 * @param[in]  od    对象定义（id_inst_ptr[0] 为列号）
 * @param[in]  len   值缓冲区长度（未使用）
 * @param[out] value 返回值缓冲区
 */
static void snmp_get_value(struct obj_def *od, u16_t len, void *value)
{
    u32_t *uint_ptr = (u32_t *)value;
    u8_t   id;

    LWIP_UNUSED_ARG(len);
    LWIP_ASSERT("invalid id", (od->id_inst_ptr[0] >= 0) && (od->id_inst_ptr[0] <= 0xff));
    id = (u8_t)od->id_inst_ptr[0];

    switch (id) {
        case 1: /* snmpInPkts */
            *uint_ptr = snmpinpkts;
            break;

        case 2: /* snmpOutPkts */
            *uint_ptr = snmpoutpkts;
            break;

        case 3: /* snmpInBadVersions */
            *uint_ptr = snmpinbadversions;
            break;

        case 4: /* snmpInBadCommunityNames */
            *uint_ptr = snmpinbadcommunitynames;
            break;

        case 5: /* snmpInBadCommunityUses */
            *uint_ptr = snmpinbadcommunityuses;
            break;

        case 6: /* snmpInASNParseErrs */
            *uint_ptr = snmpinasnparseerrs;
            break;

        case 8: /* snmpInTooBigs */
            *uint_ptr = snmpintoobigs;
            break;

        case 9: /* snmpInNoSuchNames */
            *uint_ptr = snmpinnosuchnames;
            break;

        case 10: /* snmpInBadValues */
            *uint_ptr = snmpinbadvalues;
            break;

        case 11: /* snmpInReadOnlys */
            *uint_ptr = snmpinreadonlys;
            break;

        case 12: /* snmpInGenErrs */
            *uint_ptr = snmpingenerrs;
            break;

        case 13: /* snmpInTotalReqVars */
            *uint_ptr = snmpintotalreqvars;
            break;

        case 14: /* snmpInTotalSetVars */
            *uint_ptr = snmpintotalsetvars;
            break;

        case 15: /* snmpInGetRequests */
            *uint_ptr = snmpingetrequests;
            break;

        case 16: /* snmpInGetNexts */
            *uint_ptr = snmpingetnexts;
            break;

        case 17: /* snmpInSetRequests */
            *uint_ptr = snmpinsetrequests;
            break;

        case 18: /* snmpInGetResponses */
            *uint_ptr = snmpingetresponses;
            break;

        case 19: /* snmpInTraps */
            *uint_ptr = snmpintraps;
            break;

        case 20: /* snmpOutTooBigs */
            *uint_ptr = snmpouttoobigs;
            break;

        case 21: /* snmpOutNoSuchNames */
            *uint_ptr = snmpoutnosuchnames;
            break;

        case 22: /* snmpOutBadValues */
            *uint_ptr = snmpoutbadvalues;
            break;

        case 24: /* snmpOutGenErrs */
            *uint_ptr = snmpoutgenerrs;
            break;

        case 25: /* snmpOutGetRequests */
            *uint_ptr = snmpoutgetrequests;
            break;

        case 26: /* snmpOutGetNexts */
            *uint_ptr = snmpoutgetnexts;
            break;

        case 27: /* snmpOutSetRequests */
            *uint_ptr = snmpoutsetrequests;
            break;

        case 28: /* snmpOutGetResponses */
            *uint_ptr = snmpoutgetresponses;
            break;

        case 29: /* snmpOutTraps */
            *uint_ptr = snmpouttraps;
            break;

        case 30: /* snmpEnableAuthenTraps */
            *uint_ptr = *snmpenableauthentraps_ptr;
            break;
        default:
            break;
    };
}

/**
 * @brief 在写入前校验 snmpEnableAuthenTraps 的新值
 *
 * @details 仅列号 30 可写：若存储指针已被 snmp_set_snmpenableauthentraps()
 *          重定向到可写内存，则接受 1（enabled）或 2（disabled）；
 *          若仍指向常量默认值，则只接受与默认值相同的写入（默认 2）。
 *
 * @param[in] od    对象定义（id_inst_ptr[0] 为列号）
 * @param[in] len   值长度（未使用）
 * @param[in] value 待写入的值，按 s32_t 解释
 *
 * @return 1 允许写入；0 拒绝写入
 */
static u8_t snmp_set_test(struct obj_def *od, u16_t len, void *value)
{
    u8_t id, set_ok;

    LWIP_UNUSED_ARG(len);
    set_ok = 0;
    LWIP_ASSERT("invalid id", (od->id_inst_ptr[0] >= 0) && (od->id_inst_ptr[0] <= 0xff));
    id = (u8_t)od->id_inst_ptr[0];

    if (id == 30) {
        /* snmpEnableAuthenTraps */
        s32_t *sint_ptr = (s32_t *)value;

        if (snmpenableauthentraps_ptr != &snmpenableauthentraps_default) {
            /* we should have writable non-volatile mem here */
            if ((*sint_ptr == 1) || (*sint_ptr == 2)) {
                set_ok = 1;
            }
        } else {
            /* const or hardwired value */
            if (*sint_ptr == snmpenableauthentraps_default) {
                set_ok = 1;
            }
        }
    }

    return set_ok;
}

/**
 * @brief 写入 snmpEnableAuthenTraps 的新值
 *
 * @details 列号为 30 时，把 value 的首字节写入 snmpenableauthentraps_ptr
 *          指向的存储，从而改变认证失败 trap 的开关。
 *
 * @param[in] od    对象定义（id_inst_ptr[0] 为列号）
 * @param[in] len   值长度（未使用）
 * @param[in] value 待写入的值
 *
 * @note 本函数按 u8_t 读取 value，而 snmp_set_test() 按 s32_t 校验，二者宽度
 *       不一致；在小端序下恰好都取最低字节，但语义上并不严谨，
 *       属代码现状，本批仅登记不改。
 */
static void snmp_set_value(struct obj_def *od, u16_t len, void *value)
{
    u8_t id;

    LWIP_UNUSED_ARG(len);
    LWIP_ASSERT("invalid id", (od->id_inst_ptr[0] >= 0) && (od->id_inst_ptr[0] <= 0xff));
    id = (u8_t)od->id_inst_ptr[0];

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (id == 30) {
        /* snmpEnableAuthenTraps */
        /* @todo @fixme: which kind of pointer is 'value'? s32_t or u8_t??? */
        u8_t *ptr                  = (u8_t *)value;
        *snmpenableauthentraps_ptr = *ptr;
    }
}

#endif /* LWIP_SNMP */
