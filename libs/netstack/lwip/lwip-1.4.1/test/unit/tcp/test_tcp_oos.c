/**
 * @file libs/netstack/lwip/lwip-1.4.1/test/unit/tcp/test_tcp_oos.c
 * @brief 中文简要说明
 */
#include "test_tcp_oos.h"

#include "lwip/stats.h"
#include "lwip/tcp_impl.h"
#include "tcp_helper.h"

#if !LWIP_STATS || !TCP_STATS || !MEMP_STATS
#error "This tests needs TCP- and MEMP-statistics enabled"
#endif
#if !TCP_QUEUE_OOSEQ
#error "This tests needs TCP_QUEUE_OOSEQ enabled"
#endif

/** CHECK_SEGMENTS_ON_OOSEQ:
 * 1: check count, seqno and len of segments on pcb->ooseq (strict)
 * 0: only check that bytes are received in correct order (less strict) */
#define CHECK_SEGMENTS_ON_OOSEQ 1

#if CHECK_SEGMENTS_ON_OOSEQ
#define EXPECT_OOSEQ(x) EXPECT(x)
#else
#define EXPECT_OOSEQ(x)
#endif

/* helper functions */

/**
 * @brief 统计 ooseq 队列上的段数
 *
 * @details 沿 pcb->ooseq 链表计数，不关心段内数据长度。
 *
 * @param[in] pcb 待检查的 TCP 控制块
 *
 * @return ooseq 队列中的段数
 */
static int tcp_oos_count(struct tcp_pcb *pcb)
{
    int             num = 0;
    struct tcp_seg *seg = pcb->ooseq;

    while (seg != NULL) {
        num++;
        seg = seg->next;
    }

    return num;
}

/**
 * @brief 统计 ooseq 队列上所有段包含的 pbuf 个数
 *
 * @details 对 pcb->ooseq 链表中的每个段调用 pbuf_clen() 累加其 pbuf 链长度，
 *          与 tcp_oos_count() 的区别在于同一条段可能由多个 pbuf 组成。
 *
 * @param[in] pcb 待检查的 TCP 控制块
 *
 * @return ooseq 队列占用的 pbuf 总数
 */
static int tcp_oos_pbuf_count(struct tcp_pcb *pcb)
{
    int             num = 0;
    struct tcp_seg *seg = pcb->ooseq;

    while (seg != NULL) {
        num += pbuf_clen(seg->p);
        seg = seg->next;
    }

    return num;
}

/**
 * @brief 取 ooseq 队列中指定下标段的序列号
 *
 * @details 从队首开始计数到 seg_index 后返回该段 TCP 首部中的 seqno；
 *          tcp_input() 会就地把它转成主机序，因此结果可直接与期望值比较。
 *          下标越界时调用 fail() 使当前用例失败并返回 0。
 *
 * @param[in] pcb 待检查的 TCP 控制块
 * @param[in] seg_index ooseq 队列中的段下标（从 0 开始）
 *
 * @return 该段的序列号；下标越界时返回 0
 */
static u32_t tcp_oos_seg_seqno(struct tcp_pcb *pcb, int seg_index)
{
    int             num = 0;
    struct tcp_seg *seg = pcb->ooseq;

    /* then check the actual segment */
    while (seg != NULL) {
        if (num == seg_index) {
            return seg->tcphdr->seqno;
        }

        num++;
        seg = seg->next;
    }

    fail();
    return 0;
}

/**
 * @brief 取 ooseq 队列中指定下标段的 TCP 长度
 *
 * @details TCP 长度由 TCP_TCPLEN() 计算，即数据长度加上 SYN/FIN 各占的
 *          一个序号。下标越界时调用 fail() 使当前用例失败并返回 -1。
 *
 * @param[in] pcb 待检查的 TCP 控制块
 * @param[in] seg_index ooseq 队列中的段下标（从 0 开始）
 *
 * @return 该段的 TCP 长度（含 SYN/FIN）；下标越界时返回 -1
 */
static int tcp_oos_seg_tcplen(struct tcp_pcb *pcb, int seg_index)
{
    int             num = 0;
    struct tcp_seg *seg = pcb->ooseq;

    /* then check the actual segment */
    while (seg != NULL) {
        if (num == seg_index) {
            return TCP_TCPLEN(seg);
        }

        num++;
        seg = seg->next;
    }

    fail();
    return -1;
}

/**
 * @brief 统计 ooseq 队列上所有段的 TCP 长度之和
 *
 * @details 沿 pcb->ooseq 链表累加每段的 TCP_TCPLEN()，用于校验乱序缓存
 *          的数据总量是否符合接收窗口的限制。
 *
 * @param[in] pcb 待检查的 TCP 控制块
 *
 * @return ooseq 队列上全部段的 TCP 长度之和
 */
static int tcp_oos_tcplen(struct tcp_pcb *pcb)
{
    int             len = 0;
    struct tcp_seg *seg = pcb->ooseq;

    /* then check the actual segment */
    while (seg != NULL) {
        len += TCP_TCPLEN(seg);
        seg = seg->next;
    }

    return len;
}

/**
 * @brief 用例前置钩子
 *
 * @details 调用 tcp_remove_all() 清空监听、活动与 Time-Wait 链表并断言
 *          MEMP 统计归零，使每个用例都从没有 PCB 的状态开始。
 */
static void tcp_oos_setup(void)
{
    tcp_remove_all();
}

/**
 * @brief 用例后置钩子
 *
 * @details 与前置钩子相同，再次调用 tcp_remove_all() 回收用例遗留的 PCB
 *          与 ooseq 段。
 */
static void tcp_oos_teardown(void)
{
    tcp_remove_all();
}

/* Test functions */

/**
 * @brief 用例：乱序到达的段中携带 FIN
 *
 * @details 依次注入 seqno 8..16（带 FIN）、4..11、4..13（部分重叠）、
 *          2..15（覆盖前面的部分内容）与独立的 FIN 段，最后才送入从
 *          seqno 0 开始的 in-seq 段；每一步都校验 recv/close/err 回调计数
 *          以及 ooseq 队列的段数、序列号与 TCP 长度，确认 FIN 只在乱序
 *          段中出现时缓存与合并逻辑正确。
 */
START_TEST(test_tcp_recv_ooseq_FIN_OOSEQ)
{
    struct test_tcp_counters counters;
    struct tcp_pcb          *pcb;
    struct pbuf             *p_8_9, *p_4_8, *p_4_10, *p_2_14, *p_fin, *pinseq;
    char                     data[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    ip_addr_t                remote_ip, local_ip;
    u16_t                    data_len;
    u16_t                    remote_port = 0x100, local_port = 0x101;
    struct netif             netif;
    LWIP_UNUSED_ARG(_i);

    /* initialize local vars */
    memset(&netif, 0, sizeof(netif));
    IP4_ADDR(&local_ip, 192, 168, 1, 1);
    IP4_ADDR(&remote_ip, 192, 168, 1, 2);
    data_len = sizeof(data);
    /* initialize counter struct */
    memset(&counters, 0, sizeof(counters));
    counters.expected_data_len = data_len;
    counters.expected_data     = data;

    /* create and initialize the pcb */
    pcb                        = test_tcp_new_counters_pcb(&counters);
    EXPECT_RET(pcb != NULL);
    tcp_set_state(pcb, ESTABLISHED, &local_ip, &remote_ip, local_port, remote_port);

    /* create segments */
    /* pinseq is sent as last segment! */
    pinseq = tcp_create_rx_segment(pcb, &data[0], 4, 0, 0, TCP_ACK);
    /* p1: 8 bytes before FIN */
    /*     seqno: 8..16 */
    p_8_9  = tcp_create_rx_segment(pcb, &data[8], 8, 8, 0, TCP_ACK | TCP_FIN);
    /* p2: 4 bytes before p1, including the first 4 bytes of p1 (partly duplicate) */
    /*     seqno: 4..11 */
    p_4_8  = tcp_create_rx_segment(pcb, &data[4], 8, 4, 0, TCP_ACK);
    /* p3: same as p2 but 2 bytes longer */
    /*     seqno: 4..13 */
    p_4_10 = tcp_create_rx_segment(pcb, &data[4], 10, 4, 0, TCP_ACK);
    /* p4: 14 bytes before FIN, includes data from p1 and p2, plus partly from pinseq */
    /*     seqno: 2..15 */
    p_2_14 = tcp_create_rx_segment(pcb, &data[2], 14, 2, 0, TCP_ACK);
    /* FIN, seqno 16 */
    p_fin  = tcp_create_rx_segment(pcb, NULL, 0, 16, 0, TCP_ACK | TCP_FIN);
    EXPECT(pinseq != NULL);
    EXPECT(p_8_9 != NULL);
    EXPECT(p_4_8 != NULL);
    EXPECT(p_4_10 != NULL);
    EXPECT(p_2_14 != NULL);
    EXPECT(p_fin != NULL);

    if ((pinseq != NULL) && (p_8_9 != NULL) && (p_4_8 != NULL) && (p_4_10 != NULL) && (p_2_14 != NULL) && (p_fin != NULL)) {
        /* pass the segment to tcp_input */
        test_tcp_input(p_8_9, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 0);
        EXPECT(counters.recv_calls == 0);
        EXPECT(counters.recved_bytes == 0);
        EXPECT(counters.err_calls == 0);
        /* check ooseq queue */
        EXPECT_OOSEQ(tcp_oos_count(pcb) == 1);
        EXPECT_OOSEQ(tcp_oos_seg_seqno(pcb, 0) == 8);
        EXPECT_OOSEQ(tcp_oos_seg_tcplen(pcb, 0) == 9); /* includes FIN */

        /* pass the segment to tcp_input */
        test_tcp_input(p_4_8, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 0);
        EXPECT(counters.recv_calls == 0);
        EXPECT(counters.recved_bytes == 0);
        EXPECT(counters.err_calls == 0);
        /* check ooseq queue */
        EXPECT_OOSEQ(tcp_oos_count(pcb) == 2);
        EXPECT_OOSEQ(tcp_oos_seg_seqno(pcb, 0) == 4);
        EXPECT_OOSEQ(tcp_oos_seg_tcplen(pcb, 0) == 4);
        EXPECT_OOSEQ(tcp_oos_seg_seqno(pcb, 1) == 8);
        EXPECT_OOSEQ(tcp_oos_seg_tcplen(pcb, 1) == 9); /* includes FIN */

        /* pass the segment to tcp_input */
        test_tcp_input(p_4_10, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 0);
        EXPECT(counters.recv_calls == 0);
        EXPECT(counters.recved_bytes == 0);
        EXPECT(counters.err_calls == 0);
        /* ooseq queue: unchanged */
        EXPECT_OOSEQ(tcp_oos_count(pcb) == 2);
        EXPECT_OOSEQ(tcp_oos_seg_seqno(pcb, 0) == 4);
        EXPECT_OOSEQ(tcp_oos_seg_tcplen(pcb, 0) == 4);
        EXPECT_OOSEQ(tcp_oos_seg_seqno(pcb, 1) == 8);
        EXPECT_OOSEQ(tcp_oos_seg_tcplen(pcb, 1) == 9); /* includes FIN */

        /* pass the segment to tcp_input */
        test_tcp_input(p_2_14, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 0);
        EXPECT(counters.recv_calls == 0);
        EXPECT(counters.recved_bytes == 0);
        EXPECT(counters.err_calls == 0);
        /* check ooseq queue */
        EXPECT_OOSEQ(tcp_oos_count(pcb) == 1);
        EXPECT_OOSEQ(tcp_oos_seg_seqno(pcb, 0) == 2);
        EXPECT_OOSEQ(tcp_oos_seg_tcplen(pcb, 0) == 15); /* includes FIN */

        /* pass the segment to tcp_input */
        test_tcp_input(p_fin, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 0);
        EXPECT(counters.recv_calls == 0);
        EXPECT(counters.recved_bytes == 0);
        EXPECT(counters.err_calls == 0);
        /* ooseq queue: unchanged */
        EXPECT_OOSEQ(tcp_oos_count(pcb) == 1);
        EXPECT_OOSEQ(tcp_oos_seg_seqno(pcb, 0) == 2);
        EXPECT_OOSEQ(tcp_oos_seg_tcplen(pcb, 0) == 15); /* includes FIN */

        /* pass the segment to tcp_input */
        test_tcp_input(pinseq, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 1);
        EXPECT(counters.recv_calls == 1);
        EXPECT(counters.recved_bytes == data_len);
        EXPECT(counters.err_calls == 0);
        EXPECT(pcb->ooseq == NULL);
    }

    /* make sure the pcb is freed */
    EXPECT(lwip_stats.memp[MEMP_TCP_PCB].used == 1);
    tcp_abort(pcb);
    EXPECT(lwip_stats.memp[MEMP_TCP_PCB].used == 0);
}

END_TEST

/**
 * @brief 用例：FIN 最后按序到达
 *
 * @details 先注入若干相互重叠的乱序段（seqno 1..2、4..11、3..13、2..12），
 *          再进行合并校验；随后送入 in-seq 段冲刷队列，再分别注入 seqno 15
 *          的重复段与带 FIN 的 14..16 段，检查重复段被忽略、FIN 到达后
 *          close 回调只触发一次且 ooseq 队列被清空。
 */
START_TEST(test_tcp_recv_ooseq_FIN_INSEQ)
{
    struct test_tcp_counters counters;
    struct tcp_pcb          *pcb;
    struct pbuf             *p_1_2, *p_4_8, *p_3_11, *p_2_12, *p_15_1, *p_15_1a, *pinseq, *pinseqFIN;
    char                     data[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    ip_addr_t                remote_ip, local_ip;
    u16_t                    data_len;
    u16_t                    remote_port = 0x100, local_port = 0x101;
    struct netif             netif;
    LWIP_UNUSED_ARG(_i);

    /* initialize local vars */
    memset(&netif, 0, sizeof(netif));
    IP4_ADDR(&local_ip, 192, 168, 1, 1);
    IP4_ADDR(&remote_ip, 192, 168, 1, 2);
    data_len = sizeof(data);
    /* initialize counter struct */
    memset(&counters, 0, sizeof(counters));
    counters.expected_data_len = data_len;
    counters.expected_data     = data;

    /* create and initialize the pcb */
    pcb                        = test_tcp_new_counters_pcb(&counters);
    EXPECT_RET(pcb != NULL);
    tcp_set_state(pcb, ESTABLISHED, &local_ip, &remote_ip, local_port, remote_port);

    /* create segments */
    /* p1: 7 bytes - 2 before FIN */
    /*     seqno: 1..2 */
    p_1_2     = tcp_create_rx_segment(pcb, &data[1], 2, 1, 0, TCP_ACK);
    /* p2: 4 bytes before p1, including the first 4 bytes of p1 (partly duplicate) */
    /*     seqno: 4..11 */
    p_4_8     = tcp_create_rx_segment(pcb, &data[4], 8, 4, 0, TCP_ACK);
    /* p3: same as p2 but 2 bytes longer and one byte more at the front */
    /*     seqno: 3..13 */
    p_3_11    = tcp_create_rx_segment(pcb, &data[3], 11, 3, 0, TCP_ACK);
    /* p4: 13 bytes - 2 before FIN - should be ignored as contained in p1 and p3 */
    /*     seqno: 2..13 */
    p_2_12    = tcp_create_rx_segment(pcb, &data[2], 12, 2, 0, TCP_ACK);
    /* pinseq is the first segment that is held back to create ooseq! */
    /*     seqno: 0..3 */
    pinseq    = tcp_create_rx_segment(pcb, &data[0], 4, 0, 0, TCP_ACK);
    /* p5: last byte before FIN */
    /*     seqno: 15 */
    p_15_1    = tcp_create_rx_segment(pcb, &data[15], 1, 15, 0, TCP_ACK);
    /* p6: same as p5, should be ignored */
    p_15_1a   = tcp_create_rx_segment(pcb, &data[15], 1, 15, 0, TCP_ACK);
    /* pinseqFIN: last 2 bytes plus FIN */
    /*     only segment containing seqno 14 and FIN */
    pinseqFIN = tcp_create_rx_segment(pcb, &data[14], 2, 14, 0, TCP_ACK | TCP_FIN);
    EXPECT(pinseq != NULL);
    EXPECT(p_1_2 != NULL);
    EXPECT(p_4_8 != NULL);
    EXPECT(p_3_11 != NULL);
    EXPECT(p_2_12 != NULL);
    EXPECT(p_15_1 != NULL);
    EXPECT(p_15_1a != NULL);
    EXPECT(pinseqFIN != NULL);

    if ((pinseq != NULL) && (p_1_2 != NULL) && (p_4_8 != NULL) && (p_3_11 != NULL) && (p_2_12 != NULL) && (p_15_1 != NULL) && (p_15_1a != NULL) &&
        (pinseqFIN != NULL)) {
        /* pass the segment to tcp_input */
        test_tcp_input(p_1_2, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 0);
        EXPECT(counters.recv_calls == 0);
        EXPECT(counters.recved_bytes == 0);
        EXPECT(counters.err_calls == 0);
        /* check ooseq queue */
        EXPECT_OOSEQ(tcp_oos_count(pcb) == 1);
        EXPECT_OOSEQ(tcp_oos_seg_seqno(pcb, 0) == 1);
        EXPECT_OOSEQ(tcp_oos_seg_tcplen(pcb, 0) == 2);

        /* pass the segment to tcp_input */
        test_tcp_input(p_4_8, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 0);
        EXPECT(counters.recv_calls == 0);
        EXPECT(counters.recved_bytes == 0);
        EXPECT(counters.err_calls == 0);
        /* check ooseq queue */
        EXPECT_OOSEQ(tcp_oos_count(pcb) == 2);
        EXPECT_OOSEQ(tcp_oos_seg_seqno(pcb, 0) == 1);
        EXPECT_OOSEQ(tcp_oos_seg_tcplen(pcb, 0) == 2);
        EXPECT_OOSEQ(tcp_oos_seg_seqno(pcb, 1) == 4);
        EXPECT_OOSEQ(tcp_oos_seg_tcplen(pcb, 1) == 8);

        /* pass the segment to tcp_input */
        test_tcp_input(p_3_11, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 0);
        EXPECT(counters.recv_calls == 0);
        EXPECT(counters.recved_bytes == 0);
        EXPECT(counters.err_calls == 0);
        /* check ooseq queue */
        EXPECT_OOSEQ(tcp_oos_count(pcb) == 2);
        EXPECT_OOSEQ(tcp_oos_seg_seqno(pcb, 0) == 1);
        EXPECT_OOSEQ(tcp_oos_seg_tcplen(pcb, 0) == 2);
        /* p_3_11 has removed p_4_8 from ooseq */
        EXPECT_OOSEQ(tcp_oos_seg_seqno(pcb, 1) == 3);
        EXPECT_OOSEQ(tcp_oos_seg_tcplen(pcb, 1) == 11);

        /* pass the segment to tcp_input */
        test_tcp_input(p_2_12, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 0);
        EXPECT(counters.recv_calls == 0);
        EXPECT(counters.recved_bytes == 0);
        EXPECT(counters.err_calls == 0);
        /* check ooseq queue */
        EXPECT_OOSEQ(tcp_oos_count(pcb) == 2);
        EXPECT_OOSEQ(tcp_oos_seg_seqno(pcb, 0) == 1);
        EXPECT_OOSEQ(tcp_oos_seg_tcplen(pcb, 0) == 1);
        EXPECT_OOSEQ(tcp_oos_seg_seqno(pcb, 1) == 2);
        EXPECT_OOSEQ(tcp_oos_seg_tcplen(pcb, 1) == 12);

        /* pass the segment to tcp_input */
        test_tcp_input(pinseq, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 0);
        EXPECT(counters.recv_calls == 1);
        EXPECT(counters.recved_bytes == 14);
        EXPECT(counters.err_calls == 0);
        EXPECT(pcb->ooseq == NULL);

        /* pass the segment to tcp_input */
        test_tcp_input(p_15_1, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 0);
        EXPECT(counters.recv_calls == 1);
        EXPECT(counters.recved_bytes == 14);
        EXPECT(counters.err_calls == 0);
        /* check ooseq queue */
        EXPECT_OOSEQ(tcp_oos_count(pcb) == 1);
        EXPECT_OOSEQ(tcp_oos_seg_seqno(pcb, 0) == 15);
        EXPECT_OOSEQ(tcp_oos_seg_tcplen(pcb, 0) == 1);

        /* pass the segment to tcp_input */
        test_tcp_input(p_15_1a, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 0);
        EXPECT(counters.recv_calls == 1);
        EXPECT(counters.recved_bytes == 14);
        EXPECT(counters.err_calls == 0);
        /* check ooseq queue: unchanged */
        EXPECT_OOSEQ(tcp_oos_count(pcb) == 1);
        EXPECT_OOSEQ(tcp_oos_seg_seqno(pcb, 0) == 15);
        EXPECT_OOSEQ(tcp_oos_seg_tcplen(pcb, 0) == 1);

        /* pass the segment to tcp_input */
        test_tcp_input(pinseqFIN, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 1);
        EXPECT(counters.recv_calls == 2);
        EXPECT(counters.recved_bytes == data_len);
        EXPECT(counters.err_calls == 0);
        EXPECT(pcb->ooseq == NULL);
    }

    /* make sure the pcb is freed */
    EXPECT(lwip_stats.memp[MEMP_TCP_PCB].used == 1);
    tcp_abort(pcb);
    EXPECT(lwip_stats.memp[MEMP_TCP_PCB].used == 0);
}

END_TEST

static char data_full_wnd[TCP_WND];

/**
 * @brief 用例：oseq 队列超出接收窗口时丢弃
 *
 * @details 在未配置 TCP_OOSEQ_MAX_BYTES/TCP_OOSEQ_MAX_PBUFS 时，按 MSS
 *          逐个注入乱序段直至占满接收窗口，校验 ooseq 队列长度增长符合
 *          预期；再额外注入一段越过接收窗口的数据，确认该段被丢弃、
 *          队列长度不变，最后送入 in-seq 段清空队列。
 */
START_TEST(test_tcp_recv_ooseq_overrun_rxwin)
{
#if !TCP_OOSEQ_MAX_BYTES && !TCP_OOSEQ_MAX_PBUFS
    int                      i, k;
    struct test_tcp_counters counters;
    struct tcp_pcb          *pcb;
    struct pbuf             *pinseq, *p_ovr;
    ip_addr_t                remote_ip, local_ip;
    u16_t                    remote_port = 0x100, local_port = 0x101;
    struct netif             netif;
    int                      datalen = 0;
    int                      datalen2;

    for (i = 0; i < sizeof(data_full_wnd); i++) {
        data_full_wnd[i] = (char)i;
    }

    /* initialize local vars */
    memset(&netif, 0, sizeof(netif));
    IP4_ADDR(&local_ip, 192, 168, 1, 1);
    IP4_ADDR(&remote_ip, 192, 168, 1, 2);
    /* initialize counter struct */
    memset(&counters, 0, sizeof(counters));
    counters.expected_data_len = TCP_WND;
    counters.expected_data     = data_full_wnd;

    /* create and initialize the pcb */
    pcb                        = test_tcp_new_counters_pcb(&counters);
    EXPECT_RET(pcb != NULL);
    tcp_set_state(pcb, ESTABLISHED, &local_ip, &remote_ip, local_port, remote_port);
    pcb->rcv_nxt = 0x8000;

    /* create segments */
    /* pinseq is sent as last segment! */
    pinseq       = tcp_create_rx_segment(pcb, &data_full_wnd[0], TCP_MSS, 0, 0, TCP_ACK);

    for (i = TCP_MSS, k = 0; i < TCP_WND; i += TCP_MSS, k++) {
        int          count, expected_datalen;
        struct pbuf *p = tcp_create_rx_segment(pcb, &data_full_wnd[TCP_MSS * (k + 1)], TCP_MSS, TCP_MSS * (k + 1), 0, TCP_ACK);
        EXPECT_RET(p != NULL);
        /* pass the segment to tcp_input */
        test_tcp_input(p, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 0);
        EXPECT(counters.recv_calls == 0);
        EXPECT(counters.recved_bytes == 0);
        EXPECT(counters.err_calls == 0);
        /* check ooseq queue */
        count = tcp_oos_count(pcb);
        EXPECT_OOSEQ(count == k + 1);
        datalen = tcp_oos_tcplen(pcb);

        if (i + TCP_MSS < TCP_WND) {
            expected_datalen = (k + 1) * TCP_MSS;
        } else {
            expected_datalen = TCP_WND - TCP_MSS;
        }

        if (datalen != expected_datalen) {
            EXPECT_OOSEQ(datalen == expected_datalen);
        }
    }

    /* pass in one more segment, cleary overrunning the rxwin */
    p_ovr = tcp_create_rx_segment(pcb, &data_full_wnd[TCP_MSS * (k + 1)], TCP_MSS, TCP_MSS * (k + 1), 0, TCP_ACK);
    EXPECT_RET(p_ovr != NULL);
    /* pass the segment to tcp_input */
    test_tcp_input(p_ovr, &netif);
    /* check if counters are as expected */
    EXPECT(counters.close_calls == 0);
    EXPECT(counters.recv_calls == 0);
    EXPECT(counters.recved_bytes == 0);
    EXPECT(counters.err_calls == 0);
    /* check ooseq queue */
    EXPECT_OOSEQ(tcp_oos_count(pcb) == k);
    datalen2 = tcp_oos_tcplen(pcb);
    EXPECT_OOSEQ(datalen == datalen2);

    /* now pass inseq */
    test_tcp_input(pinseq, &netif);
    EXPECT(pcb->ooseq == NULL);

    /* make sure the pcb is freed */
    EXPECT(lwip_stats.memp[MEMP_TCP_PCB].used == 1);
    tcp_abort(pcb);
    EXPECT(lwip_stats.memp[MEMP_TCP_PCB].used == 0);
#endif /* !TCP_OOSEQ_MAX_BYTES && !TCP_OOSEQ_MAX_PBUFS */
    LWIP_UNUSED_ARG(_i);
}

END_TEST

/**
 * @brief 用例：依据 TCP_OOSEQ_MAX_BYTES 限制乱序缓存
 *
 * @details 在配置了 TCP_OOSEQ_MAX_BYTES 且小于接收窗口时，故意不接收首个
 *          字节，使后续按 MSS 到达的段全部进入 ooseq；当缓存字节数达到
 *          上限后再注入一个越界段，校验该段未被接受、队列长度保持不变。
 */
START_TEST(test_tcp_recv_ooseq_max_bytes)
{
#if TCP_OOSEQ_MAX_BYTES && (TCP_OOSEQ_MAX_BYTES < (TCP_WND + 1)) &&                                                                                  \
    (PBUF_POOL_BUFSIZE >= (TCP_MSS + PBUF_LINK_HLEN + PBUF_IP_HLEN + PBUF_TRANSPORT_HLEN))
    int                      i, k;
    struct test_tcp_counters counters;
    struct tcp_pcb          *pcb;
    struct pbuf             *p_ovr;
    ip_addr_t                remote_ip, local_ip;
    u16_t                    remote_port = 0x100, local_port = 0x101;
    struct netif             netif;
    int                      datalen = 0;
    int                      datalen2;

    for (i = 0; i < sizeof(data_full_wnd); i++) {
        data_full_wnd[i] = (char)i;
    }

    /* initialize local vars */
    memset(&netif, 0, sizeof(netif));
    IP4_ADDR(&local_ip, 192, 168, 1, 1);
    IP4_ADDR(&remote_ip, 192, 168, 1, 2);
    /* initialize counter struct */
    memset(&counters, 0, sizeof(counters));
    counters.expected_data_len = TCP_WND;
    counters.expected_data     = data_full_wnd;

    /* create and initialize the pcb */
    pcb                        = test_tcp_new_counters_pcb(&counters);
    EXPECT_RET(pcb != NULL);
    tcp_set_state(pcb, ESTABLISHED, &local_ip, &remote_ip, local_port, remote_port);
    pcb->rcv_nxt = 0x8000;

    /* don't 'recv' the first segment (1 byte) so that all other segments will be ooseq */

    /* create segments and 'recv' them */
    for (k = 1, i = 1; k < TCP_OOSEQ_MAX_BYTES; k += TCP_MSS, i++) {
        int          count;
        struct pbuf *p = tcp_create_rx_segment(pcb, &data_full_wnd[k], TCP_MSS, k, 0, TCP_ACK);
        EXPECT_RET(p != NULL);
        EXPECT_RET(p->next == NULL);
        /* pass the segment to tcp_input */
        test_tcp_input(p, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 0);
        EXPECT(counters.recv_calls == 0);
        EXPECT(counters.recved_bytes == 0);
        EXPECT(counters.err_calls == 0);
        /* check ooseq queue */
        count = tcp_oos_pbuf_count(pcb);
        EXPECT_OOSEQ(count == i);
        datalen = tcp_oos_tcplen(pcb);
        EXPECT_OOSEQ(datalen == (i * TCP_MSS));
    }

    /* pass in one more segment, overrunning the limit */
    p_ovr = tcp_create_rx_segment(pcb, &data_full_wnd[k + 1], 1, k + 1, 0, TCP_ACK);
    EXPECT_RET(p_ovr != NULL);
    /* pass the segment to tcp_input */
    test_tcp_input(p_ovr, &netif);
    /* check if counters are as expected */
    EXPECT(counters.close_calls == 0);
    EXPECT(counters.recv_calls == 0);
    EXPECT(counters.recved_bytes == 0);
    EXPECT(counters.err_calls == 0);
    /* check ooseq queue (ensure the new segment was not accepted) */
    EXPECT_OOSEQ(tcp_oos_count(pcb) == (i - 1));
    datalen2 = tcp_oos_tcplen(pcb);
    EXPECT_OOSEQ(datalen2 == ((i - 1) * TCP_MSS));

    /* make sure the pcb is freed */
    EXPECT(lwip_stats.memp[MEMP_TCP_PCB].used == 1);
    tcp_abort(pcb);
    EXPECT(lwip_stats.memp[MEMP_TCP_PCB].used == 0);
#endif /* TCP_OOSEQ_MAX_BYTES && (TCP_OOSEQ_MAX_BYTES < (TCP_WND + 1)) && (PBUF_POOL_BUFSIZE >= (TCP_MSS + PBUF_LINK_HLEN + PBUF_IP_HLEN +           \
          PBUF_TRANSPORT_HLEN)) */
    LWIP_UNUSED_ARG(_i);
}

END_TEST

/**
 * @brief 用例：依据 TCP_OOSEQ_MAX_PBUFS 限制乱序缓存
 *
 * @details 在配置了 TCP_OOSEQ_MAX_PBUFS 且小于窗口可容纳报文数时，逐字节
 *          注入乱序段直到 pbuf 数量达到上限，再注入一个越界段，校验其被
 *          丢弃且队列中的 pbuf 数与 TCP 长度均保持不变。
 */
START_TEST(test_tcp_recv_ooseq_max_pbufs)
{
#if TCP_OOSEQ_MAX_PBUFS && (TCP_OOSEQ_MAX_PBUFS < ((TCP_WND / TCP_MSS) + 1)) &&                                                                      \
    (PBUF_POOL_BUFSIZE >= (TCP_MSS + PBUF_LINK_HLEN + PBUF_IP_HLEN + PBUF_TRANSPORT_HLEN))
    int                      i;
    struct test_tcp_counters counters;
    struct tcp_pcb          *pcb;
    struct pbuf             *p_ovr;
    ip_addr_t                remote_ip, local_ip;
    u16_t                    remote_port = 0x100, local_port = 0x101;
    struct netif             netif;
    int                      datalen = 0;
    int                      datalen2;

    for (i = 0; i < sizeof(data_full_wnd); i++) {
        data_full_wnd[i] = (char)i;
    }

    /* initialize local vars */
    memset(&netif, 0, sizeof(netif));
    IP4_ADDR(&local_ip, 192, 168, 1, 1);
    IP4_ADDR(&remote_ip, 192, 168, 1, 2);
    /* initialize counter struct */
    memset(&counters, 0, sizeof(counters));
    counters.expected_data_len = TCP_WND;
    counters.expected_data     = data_full_wnd;

    /* create and initialize the pcb */
    pcb                        = test_tcp_new_counters_pcb(&counters);
    EXPECT_RET(pcb != NULL);
    tcp_set_state(pcb, ESTABLISHED, &local_ip, &remote_ip, local_port, remote_port);
    pcb->rcv_nxt = 0x8000;

    /* don't 'recv' the first segment (1 byte) so that all other segments will be ooseq */

    /* create segments and 'recv' them */
    for (i = 1; i <= TCP_OOSEQ_MAX_PBUFS; i++) {
        int          count;
        struct pbuf *p = tcp_create_rx_segment(pcb, &data_full_wnd[i], 1, i, 0, TCP_ACK);
        EXPECT_RET(p != NULL);
        EXPECT_RET(p->next == NULL);
        /* pass the segment to tcp_input */
        test_tcp_input(p, &netif);
        /* check if counters are as expected */
        EXPECT(counters.close_calls == 0);
        EXPECT(counters.recv_calls == 0);
        EXPECT(counters.recved_bytes == 0);
        EXPECT(counters.err_calls == 0);
        /* check ooseq queue */
        count = tcp_oos_pbuf_count(pcb);
        EXPECT_OOSEQ(count == i);
        datalen = tcp_oos_tcplen(pcb);
        EXPECT_OOSEQ(datalen == i);
    }

    /* pass in one more segment, overrunning the limit */
    p_ovr = tcp_create_rx_segment(pcb, &data_full_wnd[i + 1], 1, i + 1, 0, TCP_ACK);
    EXPECT_RET(p_ovr != NULL);
    /* pass the segment to tcp_input */
    test_tcp_input(p_ovr, &netif);
    /* check if counters are as expected */
    EXPECT(counters.close_calls == 0);
    EXPECT(counters.recv_calls == 0);
    EXPECT(counters.recved_bytes == 0);
    EXPECT(counters.err_calls == 0);
    /* check ooseq queue (ensure the new segment was not accepted) */
    EXPECT_OOSEQ(tcp_oos_count(pcb) == (i - 1));
    datalen2 = tcp_oos_tcplen(pcb);
    EXPECT_OOSEQ(datalen2 == (i - 1));

    /* make sure the pcb is freed */
    EXPECT(lwip_stats.memp[MEMP_TCP_PCB].used == 1);
    tcp_abort(pcb);
    EXPECT(lwip_stats.memp[MEMP_TCP_PCB].used == 0);
#endif /* TCP_OOSEQ_MAX_PBUFS && (TCP_OOSEQ_MAX_BYTES < (TCP_WND + 1)) && (PBUF_POOL_BUFSIZE >= (TCP_MSS + PBUF_LINK_HLEN + PBUF_IP_HLEN +           \
          PBUF_TRANSPORT_HLEN)) */
    LWIP_UNUSED_ARG(_i);
}

END_TEST

/**
 * @brief 断言接收回调计数与 ooseq 队列状态符合期望
 *
 * @details 一次性比较 close/recv/err 回调次数、累计接收字节数，以及
 *          ooseq 队列上的段数与总 TCP 长度，供双 FIN 场景在每个报文
 *          注入后统一校验。
 *
 * @param[in] pcb 待检查的 TCP 控制块
 * @param[in] counters 回调累计的计数上下文
 * @param[in] exp_close_calls 期望的 close 回调次数
 * @param[in] exp_rx_calls 期望的 recv 回调次数
 * @param[in] exp_rx_bytes 期望的累计接收字节数
 * @param[in] exp_err_calls 期望的 err 回调次数
 * @param[in] exp_oos_count 期望的 ooseq 段数
 * @param[in] exp_oos_len 期望的 ooseq 总 TCP 长度
 */
static void check_rx_counters(
    struct tcp_pcb *pcb, struct test_tcp_counters *counters, u32_t exp_close_calls, u32_t exp_rx_calls, u32_t exp_rx_bytes, u32_t exp_err_calls,
    int exp_oos_count, int exp_oos_len)
{
    int oos_len;
    EXPECT(counters->close_calls == exp_close_calls);
    EXPECT(counters->recv_calls == exp_rx_calls);
    EXPECT(counters->recved_bytes == exp_rx_bytes);
    EXPECT(counters->err_calls == exp_err_calls);
    /* check that pbuf is queued in ooseq */
    EXPECT_OOSEQ(tcp_oos_count(pcb) == exp_oos_count);
    oos_len = tcp_oos_tcplen(pcb);
    EXPECT_OOSEQ(exp_oos_len == oos_len);
}

/**
 * @brief 构造「数据 + FIN + FIN 后数据 + 第二个 FIN」的重叠场景
 *
 * @details 一共使用 4 个报文：TCP_MSS 长度的数据、正常 FIN、FIN 之后的
 *          1 字节数据（非法）与第二个 FIN（非法）。delay_packet 的
 *          bit0~bit3 分别对应这 4 个报文，置位表示该报文先被延迟（不送入
 *          协议栈），从而与后续报文形成 ooseq 队列；随后按顺序补送被延迟的
 *          报文，每步都用 check_rx_counters() 校验回调计数与队列状态，
 *          最后确认 ooseq 队列已被清空。
 *
 * @param[in] delay_packet 延迟位掩码，决定哪些报文先不发送
 */
static void test_tcp_recv_ooseq_double_FINs(int delay_packet)
{
    int                      i, k;
    struct test_tcp_counters counters;
    struct tcp_pcb          *pcb;
    struct pbuf             *p_normal_fin, *p_data_after_fin, *p, *p_2nd_fin_ooseq;
    ip_addr_t                remote_ip, local_ip;
    u16_t                    remote_port = 0x100, local_port = 0x101;
    struct netif             netif;
    u32_t                    exp_rx_calls = 0, exp_rx_bytes = 0, exp_close_calls = 0, exp_oos_pbufs = 0, exp_oos_tcplen = 0;
    int                      first_dropped = 0xff;
    int                      last_dropped  = 0;

    for (i = 0; i < sizeof(data_full_wnd); i++) {
        data_full_wnd[i] = (char)i;
    }

    /* initialize local vars */
    memset(&netif, 0, sizeof(netif));
    IP4_ADDR(&local_ip, 192, 168, 1, 1);
    IP4_ADDR(&remote_ip, 192, 168, 1, 2);
    /* initialize counter struct */
    memset(&counters, 0, sizeof(counters));
    counters.expected_data_len = TCP_WND;
    counters.expected_data     = data_full_wnd;

    /* create and initialize the pcb */
    pcb                        = test_tcp_new_counters_pcb(&counters);
    EXPECT_RET(pcb != NULL);
    tcp_set_state(pcb, ESTABLISHED, &local_ip, &remote_ip, local_port, remote_port);
    pcb->rcv_nxt     = 0x8000;

    /* create segments */
    p                = tcp_create_rx_segment(pcb, &data_full_wnd[0], TCP_MSS, 0, 0, TCP_ACK);
    p_normal_fin     = tcp_create_rx_segment(pcb, NULL, 0, TCP_MSS, 0, TCP_ACK | TCP_FIN);
    k                = 1;
    p_data_after_fin = tcp_create_rx_segment(pcb, &data_full_wnd[TCP_MSS + 1], k, TCP_MSS + 1, 0, TCP_ACK);
    p_2nd_fin_ooseq  = tcp_create_rx_segment(pcb, NULL, 0, TCP_MSS + 1 + k, 0, TCP_ACK | TCP_FIN);

    if (delay_packet & 1) {
        /* drop normal data */
        first_dropped = 1;
        last_dropped  = 1;
    } else {
        /* send normal data */
        test_tcp_input(p, &netif);
        exp_rx_calls++;
        exp_rx_bytes += TCP_MSS;
    }

    /* check if counters are as expected */
    check_rx_counters(pcb, &counters, exp_close_calls, exp_rx_calls, exp_rx_bytes, 0, exp_oos_pbufs, exp_oos_tcplen);

    if (delay_packet & 2) {
        /* drop FIN */
        if (first_dropped > 2) {
            first_dropped = 2;
        }

        last_dropped = 2;
    } else {
        /* send FIN */
        test_tcp_input(p_normal_fin, &netif);

        if (first_dropped < 2) {
            /* already dropped packets, this one is ooseq */
            exp_oos_pbufs++;
            exp_oos_tcplen++;
        } else {
            /* inseq */
            exp_close_calls++;
        }
    }

    /* check if counters are as expected */
    check_rx_counters(pcb, &counters, exp_close_calls, exp_rx_calls, exp_rx_bytes, 0, exp_oos_pbufs, exp_oos_tcplen);

    if (delay_packet & 4) {
        /* drop data-after-FIN */
        if (first_dropped > 3) {
            first_dropped = 3;
        }

        last_dropped = 3;
    } else {
        /* send data-after-FIN */
        test_tcp_input(p_data_after_fin, &netif);

        if (first_dropped < 3) {
            /* already dropped packets, this one is ooseq */
            if (delay_packet & 2) {
                /* correct FIN was ooseq */
                exp_oos_pbufs++;
                exp_oos_tcplen += k;
            }
        } else {
            /* inseq: no change */
        }
    }

    /* check if counters are as expected */
    check_rx_counters(pcb, &counters, exp_close_calls, exp_rx_calls, exp_rx_bytes, 0, exp_oos_pbufs, exp_oos_tcplen);

    if (delay_packet & 8) {
        /* drop 2nd-FIN */
        if (first_dropped > 4) {
            first_dropped = 4;
        }

        last_dropped = 4;
    } else {
        /* send 2nd-FIN */
        test_tcp_input(p_2nd_fin_ooseq, &netif);

        if (first_dropped < 3) {
            /* already dropped packets, this one is ooseq */
            if (delay_packet & 2) {
                /* correct FIN was ooseq */
                exp_oos_pbufs++;
                exp_oos_tcplen++;
            }
        } else {
            /* inseq: no change */
        }
    }

    /* check if counters are as expected */
    check_rx_counters(pcb, &counters, exp_close_calls, exp_rx_calls, exp_rx_bytes, 0, exp_oos_pbufs, exp_oos_tcplen);

    if (delay_packet & 1) {
        /* dropped normal data before */
        test_tcp_input(p, &netif);
        exp_rx_calls++;
        exp_rx_bytes += TCP_MSS;

        if ((delay_packet & 2) == 0) {
            /* normal FIN was NOT delayed */
            exp_close_calls++;
            exp_oos_pbufs = exp_oos_tcplen = 0;
        }
    }

    /* check if counters are as expected */
    check_rx_counters(pcb, &counters, exp_close_calls, exp_rx_calls, exp_rx_bytes, 0, exp_oos_pbufs, exp_oos_tcplen);

    if (delay_packet & 2) {
        /* dropped normal FIN before */
        test_tcp_input(p_normal_fin, &netif);
        exp_close_calls++;
        exp_oos_pbufs = exp_oos_tcplen = 0;
    }

    /* check if counters are as expected */
    check_rx_counters(pcb, &counters, exp_close_calls, exp_rx_calls, exp_rx_bytes, 0, exp_oos_pbufs, exp_oos_tcplen);

    if (delay_packet & 4) {
        /* dropped data-after-FIN before */
        test_tcp_input(p_data_after_fin, &netif);
    }

    /* check if counters are as expected */
    check_rx_counters(pcb, &counters, exp_close_calls, exp_rx_calls, exp_rx_bytes, 0, exp_oos_pbufs, exp_oos_tcplen);

    if (delay_packet & 8) {
        /* dropped 2nd-FIN before */
        test_tcp_input(p_2nd_fin_ooseq, &netif);
    }

    /* check if counters are as expected */
    check_rx_counters(pcb, &counters, exp_close_calls, exp_rx_calls, exp_rx_bytes, 0, exp_oos_pbufs, exp_oos_tcplen);

    /* check that ooseq data has been dumped */
    EXPECT(pcb->ooseq == NULL);

    /* make sure the pcb is freed */
    EXPECT(lwip_stats.memp[MEMP_TCP_PCB].used == 1);
    tcp_abort(pcb);
    EXPECT(lwip_stats.memp[MEMP_TCP_PCB].used == 0);
}

/**
 * @brief 生成一个「双 FIN」场景的测试用例
 *
 * @details 定义名为 name 的 check 用例，其内部以 num 作为 delay_packet 位掩码
 *          调用 test_tcp_recv_ooseq_double_FINs()，由该掩码决定 4 个报文里
 *          哪几个先被延迟（从而落入 ooseq 队列）。
 *
 * @param[in] name 生成的用例函数名
 * @param[in] num 传给 test_tcp_recv_ooseq_double_FINs() 的延迟位掩码
 */
#define FIN_TEST(name, num)                                                                                                                          \
    START_TEST(name)                                                                                                                                 \
    {                                                                                                                                                \
        LWIP_UNUSED_ARG(_i);                                                                                                                         \
        test_tcp_recv_ooseq_double_FINs(num);                                                                                                        \
    }                                                                                                                                                \
    END_TEST
FIN_TEST(test_tcp_recv_ooseq_double_FIN_0, 0)
FIN_TEST(test_tcp_recv_ooseq_double_FIN_1, 1)
FIN_TEST(test_tcp_recv_ooseq_double_FIN_2, 2)
FIN_TEST(test_tcp_recv_ooseq_double_FIN_3, 3)
FIN_TEST(test_tcp_recv_ooseq_double_FIN_4, 4)
FIN_TEST(test_tcp_recv_ooseq_double_FIN_5, 5)
FIN_TEST(test_tcp_recv_ooseq_double_FIN_6, 6)
FIN_TEST(test_tcp_recv_ooseq_double_FIN_7, 7)
FIN_TEST(test_tcp_recv_ooseq_double_FIN_8, 8)
FIN_TEST(test_tcp_recv_ooseq_double_FIN_9, 9)
FIN_TEST(test_tcp_recv_ooseq_double_FIN_10, 10)
FIN_TEST(test_tcp_recv_ooseq_double_FIN_11, 11)
FIN_TEST(test_tcp_recv_ooseq_double_FIN_12, 12)
FIN_TEST(test_tcp_recv_ooseq_double_FIN_13, 13)
FIN_TEST(test_tcp_recv_ooseq_double_FIN_14, 14)
FIN_TEST(test_tcp_recv_ooseq_double_FIN_15, 15)

/**
 * @brief 创建 TCP 乱序队列（OOS）模块的测试套件
 *
 * @details 套件名为 "TCP_OOS"，注册 FIN 乱序/按序、超出接收窗口、受
 *          TCP_OOSEQ_MAX_BYTES/TCP_OOSEQ_MAX_PBUFS 限制的五类用例，以及
 *          FIN_TEST 宏生成的 16 个双 FIN 组合用例；统一使用
 *          tcp_oos_setup()/tcp_oos_teardown() 作为前置与后置钩子。
 *
 * @return 新建的测试套件指针
 */
Suite */**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









tcp_oos_suite(void)
{
    TFun tests[] = {test_tcp_recv_ooseq_FIN_OOSEQ,     test_tcp_recv_ooseq_FIN_INSEQ,     test_tcp_recv_ooseq_overrun_rxwin,
                    test_tcp_recv_ooseq_max_bytes,     test_tcp_recv_ooseq_max_pbufs,     test_tcp_recv_ooseq_double_FIN_0,
                    test_tcp_recv_ooseq_double_FIN_1,  test_tcp_recv_ooseq_double_FIN_2,  test_tcp_recv_ooseq_double_FIN_3,
                    test_tcp_recv_ooseq_double_FIN_4,  test_tcp_recv_ooseq_double_FIN_5,  test_tcp_recv_ooseq_double_FIN_6,
                    test_tcp_recv_ooseq_double_FIN_7,  test_tcp_recv_ooseq_double_FIN_8,  test_tcp_recv_ooseq_double_FIN_9,
                    test_tcp_recv_ooseq_double_FIN_10, test_tcp_recv_ooseq_double_FIN_11, test_tcp_recv_ooseq_double_FIN_12,
                    test_tcp_recv_ooseq_double_FIN_13, test_tcp_recv_ooseq_double_FIN_14, test_tcp_recv_ooseq_double_FIN_15};
    return create_suite("TCP_OOS", tests, sizeof(tests) / sizeof(TFun), tcp_oos_setup, tcp_oos_teardown);
}
