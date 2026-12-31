/**
 * @file libs/netstack/lwip/lwip-1.4.1/test/unit/tcp/tcp_helper.c
 * @brief 中文简要说明
 */
#include "tcp_helper.h"

#include "lwip/inet_chksum.h"
#include "lwip/pbuf.h"
#include "lwip/stats.h"
#include "lwip/tcp_impl.h"

#if !LWIP_STATS || !TCP_STATS || !MEMP_STATS
#error "This tests needs TCP- and MEMP-statistics enabled"
#endif

/**
 * @brief 释放给定链表上的全部 TCP PCB
 *
 * @details 沿 pcb->next 遍历链表，对每个 PCB 调用 tcp_abort()，由协议栈
 *          负责把它从所在链表摘除并释放相关资源。
 *
 * @param[in] pcb_list 待释放的 PCB 链表首指针
 */
static void tcp_remove(struct tcp_pcb *pcb_list)
{
    struct tcp_pcb *pcb = pcb_list;
    struct tcp_pcb *pcb2;

    while (pcb != NULL) {
        pcb2 = pcb;
        pcb  = pcb->next;
        tcp_abort(pcb2);
    }
}

/**
 * @brief 清空监听、活动与 Time-Wait 三条全局 PCB 链表
 *
 * @details 分别处理 tcp_listen_pcbs、tcp_active_pcbs 与 tcp_tw_pcbs
 *          （bound 链表未导出，无法直接访问）；随后断言
 *          MEMP_TCP_PCB、MEMP_TCP_PCB_LISTEN、MEMP_TCP_SEG 与
 *          MEMP_PBUF_POOL 的使用计数均已归零，保证用例之间不残留状态。
 */
void tcp_remove_all(void)
{
    tcp_remove(tcp_listen_pcbs.pcbs);
    tcp_remove(tcp_active_pcbs);
    tcp_remove(tcp_tw_pcbs);
    fail_unless(lwip_stats.memp[MEMP_TCP_PCB].used == 0);
    fail_unless(lwip_stats.memp[MEMP_TCP_PCB_LISTEN].used == 0);
    fail_unless(lwip_stats.memp[MEMP_TCP_SEG].used == 0);
    fail_unless(lwip_stats.memp[MEMP_PBUF_POOL].used == 0);
}

/**
 * @brief 构造一个可直接交给 tcp_input() 的 IP+TCP 报文
 *
 * @details 以 PBUF_POOL 分配 sizeof(struct ip_hdr) + sizeof(struct tcp_hdr) +
 *          data_len 大小的 pbuf，先填充 IPv4 首部（版本、首部长度、TOS、
 *          总长度与首部校验和），再把 payload 指针前移到 TCP 首部并填充
 *          端口、seqno/ackno、首部长度、标志与窗口；data_len 非 0 时继续
 *          前移拷贝数据，最后用 inet_chksum_pseudo() 计算 TCP 校验和并把
 *          payload 指针移回 IP 首部。
 *
 * @param[in] src_ip 源 IP 地址
 * @param[in] dst_ip 目的 IP 地址
 * @param[in] src_port 源端口（主机序，内部转为网络序）
 * @param[in] dst_port 目的端口（主机序，内部转为网络序）
 * @param[in] data TCP 数据区，data_len 为 0 时可为 NULL
 * @param[in] data_len 数据长度
 * @param[in] seqno TCP 序列号（主机序）
 * @param[in] ackno TCP 确认号（主机序）
 * @param[in] headerflags TCP 首部标志位（如 TCP_ACK、TCP_FIN）
 * @param[in] wnd 通告窗口大小（主机序）
 *
 * @return 构造好的报文；分配失败或首部放不下时返回 NULL
 */
static struct pbuf *tcp_create_segment_wnd(
    ip_addr_t *src_ip, ip_addr_t *dst_ip, u16_t src_port, u16_t dst_port, void *data, size_t data_len, u32_t seqno, u32_t ackno, u8_t headerflags,
    u16_t wnd)
{
    struct pbuf    *p, *q;
    struct ip_hdr  *iphdr;
    struct tcp_hdr *tcphdr;
    u16_t           pbuf_len = (u16_t)(sizeof(struct ip_hdr) + sizeof(struct tcp_hdr) + data_len);

    p                        = pbuf_alloc(PBUF_RAW, pbuf_len, PBUF_POOL);
    EXPECT_RETNULL(p != NULL);
    /* first pbuf must be big enough to hold the headers */
    EXPECT_RETNULL(p->len >= (sizeof(struct ip_hdr) + sizeof(struct tcp_hdr)));

    if (data_len > 0) {
        /* first pbuf must be big enough to hold at least 1 data byte, too */
        EXPECT_RETNULL(p->len > (sizeof(struct ip_hdr) + sizeof(struct tcp_hdr)));
    }

    for (q = p; q != NULL; q = q->next) {
        memset(q->payload, 0, q->len);
    }

    iphdr            = p->payload;
    /* fill IP header */
    iphdr->dest.addr = dst_ip->addr;
    iphdr->src.addr  = src_ip->addr;
    IPH_VHL_SET(iphdr, 4, IP_HLEN / 4);
    IPH_TOS_SET(iphdr, 0);
    IPH_LEN_SET(iphdr, htons(p->tot_len));
    IPH_CHKSUM_SET(iphdr, inet_chksum(iphdr, IP_HLEN));

    /* let p point to TCP header */
    pbuf_header(p, -(s16_t)sizeof(struct ip_hdr));

    tcphdr        = p->payload;
    tcphdr->src   = htons(src_port);
    tcphdr->dest  = htons(dst_port);
    tcphdr->seqno = htonl(seqno);
    tcphdr->ackno = htonl(ackno);
    TCPH_HDRLEN_SET(tcphdr, sizeof(struct tcp_hdr) / 4);
    TCPH_FLAGS_SET(tcphdr, headerflags);
    tcphdr->wnd = htons(wnd);

    if (data_len > 0) {
        /* let p point to TCP data */
        pbuf_header(p, -(s16_t)sizeof(struct tcp_hdr));
        /* copy data */
        pbuf_take(p, data, data_len);
        /* let p point to TCP header again */
        pbuf_header(p, sizeof(struct tcp_hdr));
    }

    /* calculate checksum */

    tcphdr->chksum = inet_chksum_pseudo(p, src_ip, dst_ip, IP_PROTO_TCP, p->tot_len);

    pbuf_header(p, sizeof(struct ip_hdr));

    return p;
}

/**
 * @brief 构造一个窗口为 TCP_WND 的 IP+TCP 报文
 *
 * @details 直接转调 tcp_create_segment_wnd()，窗口字段固定使用默认的
 *          接收窗口 TCP_WND。
 *
 * @param[in] src_ip 源 IP 地址
 * @param[in] dst_ip 目的 IP 地址
 * @param[in] src_port 源端口（主机序）
 * @param[in] dst_port 目的端口（主机序）
 * @param[in] data TCP 数据区，data_len 为 0 时可为 NULL
 * @param[in] data_len 数据长度
 * @param[in] seqno TCP 序列号（主机序）
 * @param[in] ackno TCP 确认号（主机序）
 * @param[in] headerflags TCP 首部标志位
 *
 * @return 构造好的报文；失败时返回 NULL
 */
struct pbuf *tcp_create_segment(
    ip_addr_t *src_ip, ip_addr_t *dst_ip, u16_t src_port, u16_t dst_port, void *data, size_t data_len, u32_t seqno, u32_t ackno, u8_t headerflags)
{
    return tcp_create_segment_wnd(src_ip, dst_ip, src_port, dst_port, data, data_len, seqno, ackno, headerflags, TCP_WND);
}

/**
 * @brief 以 pcb 为参照构造一个「收到」方向的 TCP 报文
 *
 * @details 取 pcb 的本地/远端地址与端口作为报文的源与目的（即反方向），
 *          序列号取 pcb->rcv_nxt + seqno_offset，确认号取
 *          pcb->lastack + ackno_offset，从而可以构造乱序、重传等场景。
 *
 * @param[in] pcb 作为参照的 TCP 控制块
 * @param[in] data TCP 数据区，data_len 为 0 时可为 NULL
 * @param[in] data_len 数据长度
 * @param[in] seqno_offset 相对 pcb->rcv_nxt 的序列号偏移
 * @param[in] ackno_offset 相对 pcb->lastack 的确认号偏移
 * @param[in] headerflags TCP 首部标志位
 *
 * @return 构造好的报文；失败时返回 NULL
 */
struct pbuf *tcp_create_rx_segment(struct tcp_pcb *pcb, void *data, size_t data_len, u32_t seqno_offset, u32_t ackno_offset, u8_t headerflags)
{
    return tcp_create_segment(
        &pcb->remote_ip, &pcb->local_ip, pcb->remote_port, pcb->local_port, data, data_len, pcb->rcv_nxt + seqno_offset, pcb->lastack + ackno_offset,
        headerflags);
}

/**
 * @brief 以 pcb 为参照构造 TCP 报文并指定通告窗口
 *
 * @details 与 tcp_create_rx_segment() 相同（地址、端口取自 pcb，序列号与
 *          确认号分别相对 rcv_nxt、lastack 偏移），额外允许指定窗口字段，
 *          用于零窗口探测等场景。
 *
 * @param[in] pcb 作为参照的 TCP 控制块
 * @param[in] data TCP 数据区，data_len 为 0 时可为 NULL
 * @param[in] data_len 数据长度
 * @param[in] seqno_offset 相对 pcb->rcv_nxt 的序列号偏移
 * @param[in] ackno_offset 相对 pcb->lastack 的确认号偏移
 * @param[in] headerflags TCP 首部标志位
 * @param[in] wnd 通告窗口大小（主机序）
 *
 * @return 构造好的报文；失败时返回 NULL
 */
struct pbuf *tcp_create_rx_segment_wnd(
    struct tcp_pcb *pcb, void *data, size_t data_len, u32_t seqno_offset, u32_t ackno_offset, u8_t headerflags, u16_t wnd)
{
    return tcp_create_segment_wnd(
        &pcb->remote_ip, &pcb->local_ip, pcb->remote_port, pcb->local_port, data, data_len, pcb->rcv_nxt + seqno_offset, pcb->lastack + ackno_offset,
        headerflags, wnd);
}

/**
 * @brief 把 PCB 强制置入指定状态并登记到对应的全局链表
 *
 * @details 直接改写 pcb->state，然后按状态挂链：ESTABLISHED 挂
 *          tcp_active_pcbs，LISTEN 挂 tcp_listen_pcbs.pcbs，TIME_WAIT 挂
 *          tcp_tw_pcbs，并填写本地（及远端）地址与端口；其他状态直接
 *          fail() 断言失败。
 *
 * @param[in,out] pcb 待设置的 TCP 控制块
 * @param[in] state 目标状态
 * @param[in] local_ip 本地 IP 地址
 * @param[in] remote_ip 远端 IP 地址（LISTEN 状态不使用）
 * @param[in] local_port 本地端口
 * @param[in] remote_port 远端端口（LISTEN 状态不使用）
 *
 * @note 本函数只做正向注册，不会先把 pcb 从原链表摘除，对已挂链的 PCB
 *       重复调用会造成重复挂链（源码中的 @todo 亦指出这一点）。
 *       属代码现状，本批仅登记不改。
 */
void tcp_set_state(struct tcp_pcb *pcb, enum tcp_state state, ip_addr_t *local_ip, ip_addr_t *remote_ip, u16_t local_port, u16_t remote_port)
{
    /* @todo: are these all states? */
    /* @todo: remove from previous list */
    pcb->state = state;

    if (state == ESTABLISHED) {
        TCP_REG(&tcp_active_pcbs, pcb);
        pcb->local_ip.addr  = local_ip->addr;
        pcb->local_port     = local_port;
        pcb->remote_ip.addr = remote_ip->addr;
        pcb->remote_port    = remote_port;
    } else if (state == LISTEN) {
        TCP_REG(&tcp_listen_pcbs.pcbs, pcb);
        pcb->local_ip.addr = local_ip->addr;
        pcb->local_port    = local_port;
    } else if (state == TIME_WAIT) {
        TCP_REG(&tcp_tw_pcbs, pcb);
        pcb->local_ip.addr  = local_ip->addr;
        pcb->local_port     = local_port;
        pcb->remote_ip.addr = remote_ip->addr;
        pcb->remote_port    = remote_port;
    } else {
        fail();
    }
}

/**
 * @brief tcp_err 回调：记录连接出错次数与最后一次错误码
 *
 * @details 把 last_err 更新为 err 并递增 err_calls，用例据此判断协议栈
 *          是否在预期时机上报了错误。
 *
 * @param[in,out] arg 指向 struct test_tcp_counters 的计数上下文
 * @param[in] err 协议栈上报的错误码
 */
void test_tcp_counters_err(void *arg, err_t err)
{
    struct test_tcp_counters *counters = arg;
    EXPECT_RET(arg != NULL);
    counters->err_calls++;
    counters->last_err = err;
}

/**
 * @brief 逐字节比对收到的报文内容与期望数据
 *
 * @details 未设置 expected_data 时直接返回；否则先把报文总长与剩余期望
 *          长度比较，再沿 pbuf 链按顺序逐字节比对，确保数据未乱序、
 *          未重复。
 *
 * @param[in,out] counters 计数上下文，包含期望数据与已接收字节数
 * @param[in] p 刚收到的报文链
 */
static void test_tcp_counters_check_rxdata(struct test_tcp_counters *counters, struct pbuf *p)
{
    struct pbuf *q;
    u32_t        i, received;

    if (counters->expected_data == NULL) {
        /* no data to compare */
        return;
    }

    EXPECT_RET(counters->recved_bytes + p->tot_len <= counters->expected_data_len);
    received = counters->recved_bytes;

    for (q = p; q != NULL; q = q->next) {
        char *data = q->payload;

        for (i = 0; i < q->len; i++) {
            EXPECT_RET(data[i] == counters->expected_data[received]);
            received++;
        }
    }

    EXPECT(received == counters->recved_bytes + p->tot_len);
}

/**
 * @brief tcp_recv 回调：累计接收统计并校验数据顺序
 *
 * @details 报文非空时，若尚未收到过 FIN 则递增 recv_calls、比对数据并累加
 *          recved_bytes，否则记入 recv_calls_after_close / recved_bytes_after_close
 *          （属于异常路径），最后释放报文；报文为空表示对端关闭，递增
 *          close_calls。函数末尾断言关闭之后不应再收到任何数据。
 *
 * @param[in,out] arg 指向 struct test_tcp_counters 的计数上下文
 * @param[in] pcb 收到数据的 TCP 控制块
 * @param[in] p 收到的报文，NULL 表示对端已关闭连接
 * @param[in] err 随报文一起上报的错误码
 *
 * @return 恒为 ERR_OK
 */
err_t test_tcp_counters_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    struct test_tcp_counters *counters = arg;
    EXPECT_RETX(arg != NULL, ERR_OK);
    EXPECT_RETX(pcb != NULL, ERR_OK);
    EXPECT_RETX(err == ERR_OK, ERR_OK);

    if (p != NULL) {
        if (counters->close_calls == 0) {
            counters->recv_calls++;
            test_tcp_counters_check_rxdata(counters, p);
            counters->recved_bytes += p->tot_len;
        } else {
            counters->recv_calls_after_close++;
            counters->recved_bytes_after_close += p->tot_len;
        }

        pbuf_free(p);
    } else {
        counters->close_calls++;
    }

    EXPECT(counters->recv_calls_after_close == 0 && counters->recved_bytes_after_close == 0);
    return ERR_OK;
}

/**
 * @brief 申请一个 PCB 并挂上测试用的回调与发送窗口
 *
 * @details tcp_new() 成功后把 counters 设为 tcp_arg，注册
 *          test_tcp_counters_recv() 与 test_tcp_counters_err() 作为
 *          recv/err 回调，并把 snd_wnd、snd_wnd_max 初始化为 TCP_WND。
 *
 * @param[in,out] counters 由回调累计收发统计的上下文
 *
 * @return 新建的 PCB；tcp_new() 失败时返回 NULL
 */
struct tcp_pcb *test_tcp_new_counters_pcb(struct test_tcp_counters *counters)
{
    struct tcp_pcb *pcb = tcp_new();

    if (pcb != NULL) {
        /* set up args and callbacks */
        tcp_arg(pcb, counters);
        tcp_recv(pcb, test_tcp_counters_recv);
        tcp_err(pcb, test_tcp_counters_err);
        pcb->snd_wnd     = TCP_WND;
        pcb->snd_wnd_max = TCP_WND;
    }

    return pcb;
}

/**
 * @brief 在补齐全局输入上下文后调用 tcp_input()
 *
 * @details tcp_input() 依赖 current_iphdr_dest/current_iphdr_src、
 *          current_netif 与 current_header 这几个全局量，这里先用报文
 *          IP 首部中的地址填充它们，调用后统一清空，避免污染后续用例。
 *
 * @param[in] p 待送入协议栈的报文（payload 指向 IP 首部）
 * @param[in] inp 收到该报文的网络接口
 */
void test_tcp_input(struct pbuf *p, struct netif *inp)
{
    struct ip_hdr *iphdr = (struct ip_hdr *)p->payload;
    ip_addr_copy(current_iphdr_dest, iphdr->dest);
    ip_addr_copy(current_iphdr_src, iphdr->src);
    current_netif  = inp;
    current_header = iphdr;

    tcp_input(p, inp);

    current_iphdr_dest.addr = 0;
    current_iphdr_src.addr  = 0;
    current_netif           = NULL;
    current_header          = NULL;
}

/**
 * @brief 测试网卡的 IP 层发送回调
 *
 * @details 递增 num_tx_calls 并累加 num_tx_bytes 统计发送次数与字节数；
 *          当 txcounters->copy_tx_packets 为真时，额外把报文拷贝到
 *          PBUF_RAM 并追加到 tx_packets 链，供用例检查实际发出的内容。
 *
 * @param[in] netif 发送报文的网络接口（其 state 即 txcounters）
 * @param[in] p 待发送的报文
 * @param[in] ipaddr 下一跳地址，本测试未使用
 *
 * @return 恒为 ERR_OK
 */
static err_t test_tcp_netif_output(struct netif *netif, struct pbuf *p, ip_addr_t *ipaddr)
{
    struct test_tcp_txcounters *txcounters = (struct test_tcp_txcounters *)netif->state;
    LWIP_UNUSED_ARG(ipaddr);
    txcounters->num_tx_calls++;
    txcounters->num_tx_bytes += p->tot_len;

    if (txcounters->copy_tx_packets) {
        struct pbuf *p_copy = pbuf_alloc(PBUF_LINK, p->tot_len, PBUF_RAM);
        err_t        err;
        EXPECT(p_copy != NULL);
        err = pbuf_copy(p_copy, p);
        EXPECT(err == ERR_OK);

        if (txcounters->tx_packets == NULL) {
            txcounters->tx_packets = p_copy;
        } else {
            pbuf_cat(txcounters->tx_packets, p_copy);
        }
    }

    return ERR_OK;
}

/**
 * @brief 初始化一个仅用于测试的网络接口
 *
 * @details 清零 netif 与 txcounters，设置 output 回调与 state、置
 *          NETIF_FLAG_UP 标志、填写 IP 地址与掩码；若该 netif 尚未在
 *          netif_list 中，则把它作为链表头挂入。
 *
 * @param[in,out] netif 待初始化的网络接口（由调用者提供存储）
 * @param[out] txcounters 发送统计上下文
 * @param[in] ip_addr 该接口的 IP 地址
 * @param[in] netmask 该接口的子网掩码
 *
 * @note 挂链时直接赋值 netif_list 头指针而非追加到链表尾部，若环境中已
 *       存在其它 netif，原有链表会被覆盖。属代码现状，本批仅登记不改。
 */
void test_tcp_init_netif(struct netif *netif, struct test_tcp_txcounters *txcounters, ip_addr_t *ip_addr, ip_addr_t *netmask)
{
    struct netif *n;
    memset(netif, 0, sizeof(struct netif));
    memset(txcounters, 0, sizeof(struct test_tcp_txcounters));
    netif->output = test_tcp_netif_output;
    netif->state  = txcounters;
    netif->flags |= NETIF_FLAG_UP;
    ip_addr_copy(netif->netmask, *netmask);
    ip_addr_copy(netif->ip_addr, *ip_addr);

    for (n = netif_list; n != NULL; n = n->next) {
        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (n == netif) {
            return;
        }
    }

    netif->next = NULL;
    netif_list  = netif;
}
