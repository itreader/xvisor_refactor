#include "test_etharp.h"

#include "lwip/stats.h"
#include "lwip/udp.h"
#include "netif/etharp.h"

#if !LWIP_STATS || !UDP_STATS || !MEMP_STATS || !ETHARP_STATS
#error "This tests needs UDP-, MEMP- and ETHARP-statistics enabled"
#endif
#if !ETHARP_SUPPORT_STATIC_ENTRIES
#error "This test needs ETHARP_SUPPORT_STATIC_ENTRIES enabled"
#endif

static struct netif test_netif;
static ip_addr_t    test_ipaddr, test_netmask, test_gw;
struct eth_addr     test_ethaddr  = {1, 1, 1, 1, 1, 1};
struct eth_addr     test_ethaddr2 = {1, 1, 1, 1, 1, 2};
struct eth_addr     test_ethaddr3 = {1, 1, 1, 1, 1, 3};
struct eth_addr     test_ethaddr4 = {1, 1, 1, 1, 1, 4};
static int          linkoutput_ctr;

/**
 * @brief 清空 ARP 表中的动态表项
 *
 * @details ARP 动态表项只能由定时器驱动老化，因此连续调用 etharp_tmr()
 *          0xff 次，使所有动态表项因超时被删除（静态表项不受影响）。
 */
static void etharp_remove_all(void)
{
    int i;

    /* call etharp_tmr often enough to have all entries cleaned */
    for (i = 0; i < 0xff; i++) {
        etharp_tmr();
    }
}

/**
 * @brief 测试网卡的链路层发送回调
 *
 * @details 断言传入的 netif 就是全局模拟网卡 test_netif 且报文非空，随后递增
 *          linkoutput_ctr 计数；用例据此判断协议栈是否真的发出了报文。
 *
 * @param[in] netif 要发送报文的网络接口
 * @param[in] p 待发送的报文
 *
 * @return 恒为 ERR_OK
 */
static err_t default_netif_linkoutput(struct netif *netif, struct pbuf *p)
{
    fail_unless(netif == &test_netif);
    fail_unless(p != NULL);
    linkoutput_ctr++;
    return ERR_OK;
}

/**
 * @brief 测试网卡的初始化回调
 *
 * @details 挂接 linkoutput/output 回调，设置 MTU 为 1500、标志位
 *          NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_LINK_UP，
 *          并把硬件地址长度设为 ETHARP_HWADDR_LEN。
 *
 * @param[in,out] netif 由 netif_add() 传入、待初始化的网络接口
 *
 * @return 恒为 ERR_OK
 */
static err_t default_netif_init(struct netif *netif)
{
    fail_unless(netif != NULL);
    netif->linkoutput = default_netif_linkoutput;
    netif->output     = etharp_output;
    netif->mtu        = 1500;
    netif->flags      = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_LINK_UP;
    netif->hwaddr_len = ETHARP_HWADDR_LEN;
    return ERR_OK;
}

/**
 * @brief 构造并注册模拟的默认网络接口
 *
 * @details 把全局 test_ipaddr 与 test_gw 都设为 192.168.0.1、test_netmask 设为
 *          255.255.0.0；断言当前没有默认 netif 后，用 netif_add() 注册
 *          test_netif 并设为默认接口，最后 netif_set_up() 使其进入 up 状态。
 */
static void default_netif_add(void)
{
    IP4_ADDR(&test_gw, 192, 168, 0, 1);
    IP4_ADDR(&test_ipaddr, 192, 168, 0, 1);
    IP4_ADDR(&test_netmask, 255, 255, 0, 0);

    fail_unless(netif_default == NULL);
    netif_set_default(netif_add(&test_netif, &test_ipaddr, &test_netmask, &test_gw, NULL, default_netif_init, NULL));
    netif_set_up(&test_netif);
}

/**
 * @brief 注销模拟的默认网络接口
 *
 * @details 断言当前默认 netif 仍是 test_netif，然后调用 netif_remove() 将其
 *          从 netif_list 摘除并清除默认接口。
 */
static void default_netif_remove(void)
{
    fail_unless(netif_default == &test_netif);
    netif_remove(&test_netif);
}

/**
 * @brief 构造一个 ARP 应答报文并注入输入路径
 *
 * @details 申请 PBUF_RAM 缓冲区，依次填充以太网头（目的 test_ethaddr、源
 *          test_ethaddr2、类型 ETHTYPE_ARP）与 ARP 头（opcode 为 ARP_REPLY、
 *          发送方 IP 为 addr、目标 IP 为 test_ipaddr），再逐字节写入双方
 *          硬件地址；最后通过 ethernet_input() 交给 test_netif，使协议栈
 *          学习到 addr 对应的 MAC 地址并发出此前排队的报文。
 *
 * @param[in] addr 应答报文声明的发送方 IP 地址，即期望被学习到的表项地址
 */
static void create_arp_response(ip_addr_t *addr)
{
    int                k;
    struct eth_hdr    *ethhdr;
    struct etharp_hdr *etharphdr;
    struct pbuf       *p = pbuf_alloc(PBUF_RAW, sizeof(struct eth_hdr) + sizeof(struct etharp_hdr), PBUF_RAM);

    if (p == NULL) {
        FAIL_RET();
    }

    ethhdr              = (struct eth_hdr *)p->payload;
    etharphdr           = (struct etharp_hdr *)(ethhdr + 1);

    ethhdr->dest        = test_ethaddr;
    ethhdr->src         = test_ethaddr2;
    ethhdr->type        = htons(ETHTYPE_ARP);

    etharphdr->hwtype   = htons(/*HWTYPE_ETHERNET*/ 1);
    etharphdr->proto    = htons(ETHTYPE_IP);
    etharphdr->hwlen    = ETHARP_HWADDR_LEN;
    etharphdr->protolen = sizeof(ip_addr_t);
    etharphdr->opcode   = htons(ARP_REPLY);

    SMEMCPY(&etharphdr->sipaddr, addr, sizeof(ip_addr_t));
    SMEMCPY(&etharphdr->dipaddr, &test_ipaddr, sizeof(ip_addr_t));

    k = 6;

    while (k > 0) {
        k--;
        /* Write the ARP MAC-Addresses */
        etharphdr->shwaddr.addr[k] = test_ethaddr2.addr[k];
        etharphdr->dhwaddr.addr[k] = test_ethaddr.addr[k];
        /* Write the Ethernet MAC-Addresses */
        ethhdr->dest.addr[k]       = test_ethaddr.addr[k];
        ethhdr->src.addr[k]        = test_ethaddr2.addr[k];
    }

    ethernet_input(p, &test_netif);
}

/**
 * @brief 用例前置钩子
 *
 * @details 先清空 ARP 动态表项，再注册模拟默认网卡，使每个用例都从
 *          「ARP 表为空且 netif_default 为 test_netif」的状态开始。
 */
static void etharp_setup(void)
{
    etharp_remove_all();
    default_netif_add();
}

/**
 * @brief 用例后置钩子
 *
 * @details 清空 ARP 动态表项并注销模拟默认网卡，避免用例之间互相影响。
 */
static void etharp_teardown(void)
{
    etharp_remove_all();
    default_netif_remove();
}

/**
 * @brief 用例：校验 ARP 表的动态表项、静态表项与老化行为
 *
 * @details 通过 UDP 发包触发 ARP 请求、再用 create_arp_response() 注入应答，
 *          结合 linkoutput_ctr 计数校验 etharp_find_addr() 返回的表项下标；
 *          在启用 ETHARP_SUPPORT_STATIC_ENTRIES 时还验证静态表项的建立、
 *          不被动态表项覆盖、不被 etharp_tmr() 老化以及删除后的查询结果。
 */
START_TEST(test_etharp_table)
{
#if ETHARP_SUPPORT_STATIC_ENTRIES
    err_t err;
#endif /* ETHARP_SUPPORT_STATIC_ENTRIES */
    s8_t             idx;
    ip_addr_t       *unused_ipaddr;
    struct eth_addr *unused_ethaddr;
    struct udp_pcb  *pcb;
    LWIP_UNUSED_ARG(_i);

    if (netif_default != &test_netif) {
        fail("This test needs a default netif");
    }

    linkoutput_ctr = 0;

    pcb            = udp_new();
    fail_unless(pcb != NULL);

    if (pcb != NULL) {
        ip_addr_t adrs[ARP_TABLE_SIZE + 2];
        int       i;

        for (i = 0; i < ARP_TABLE_SIZE + 2; i++) {
            IP4_ADDR(&adrs[i], 192, 168, 0, i + 2);
        }

        /* fill ARP-table with dynamic entries */
        for (i = 0; i < ARP_TABLE_SIZE; i++) {
            struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, 10, PBUF_RAM);
            fail_unless(p != NULL);

            if (p != NULL) {
                err_t err = udp_sendto(pcb, p, &adrs[i], 123);
                fail_unless(err == ERR_OK);
                /* etharp request sent? */
                fail_unless(linkoutput_ctr == (2 * i) + 1);
                pbuf_free(p);

                /* create an ARP response */
                create_arp_response(&adrs[i]);
                /* queued UDP packet sent? */
                fail_unless(linkoutput_ctr == (2 * i) + 2);

                idx = etharp_find_addr(NULL, &adrs[i], &unused_ethaddr, &unused_ipaddr);
                fail_unless(idx == i);
                etharp_tmr();
            }
        }

        linkoutput_ctr = 0;
#if ETHARP_SUPPORT_STATIC_ENTRIES
        /* create one static entry */
        err = etharp_add_static_entry(&adrs[ARP_TABLE_SIZE], &test_ethaddr3);
        fail_unless(err == ERR_OK);
        idx = etharp_find_addr(NULL, &adrs[ARP_TABLE_SIZE], &unused_ethaddr, &unused_ipaddr);
        fail_unless(idx == 0);
        fail_unless(linkoutput_ctr == 0);
#endif /* ETHARP_SUPPORT_STATIC_ENTRIES */

        linkoutput_ctr = 0;

        /* fill ARP-table with dynamic entries */
        for (i = 0; i < ARP_TABLE_SIZE; i++) {
            struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, 10, PBUF_RAM);
            fail_unless(p != NULL);

            if (p != NULL) {
                err_t err = udp_sendto(pcb, p, &adrs[i], 123);
                fail_unless(err == ERR_OK);
                /* etharp request sent? */
                fail_unless(linkoutput_ctr == (2 * i) + 1);
                pbuf_free(p);

                /* create an ARP response */
                create_arp_response(&adrs[i]);
                /* queued UDP packet sent? */
                fail_unless(linkoutput_ctr == (2 * i) + 2);

                idx = etharp_find_addr(NULL, &adrs[i], &unused_ethaddr, &unused_ipaddr);

                if (i < ARP_TABLE_SIZE - 1) {
                    fail_unless(idx == i + 1);
                } else {
                    /* the last entry must not overwrite the static entry! */
                    fail_unless(idx == 1);
                }

                etharp_tmr();
            }
        }

#if ETHARP_SUPPORT_STATIC_ENTRIES
        /* create a second static entry */
        err = etharp_add_static_entry(&adrs[ARP_TABLE_SIZE + 1], &test_ethaddr4);
        fail_unless(err == ERR_OK);
        idx = etharp_find_addr(NULL, &adrs[ARP_TABLE_SIZE], &unused_ethaddr, &unused_ipaddr);
        fail_unless(idx == 0);
        idx = etharp_find_addr(NULL, &adrs[ARP_TABLE_SIZE + 1], &unused_ethaddr, &unused_ipaddr);
        fail_unless(idx == 2);
        /* and remove it again */
        err = etharp_remove_static_entry(&adrs[ARP_TABLE_SIZE + 1]);
        fail_unless(err == ERR_OK);
        idx = etharp_find_addr(NULL, &adrs[ARP_TABLE_SIZE], &unused_ethaddr, &unused_ipaddr);
        fail_unless(idx == 0);
        idx = etharp_find_addr(NULL, &adrs[ARP_TABLE_SIZE + 1], &unused_ethaddr, &unused_ipaddr);
        fail_unless(idx == -1);
#endif /* ETHARP_SUPPORT_STATIC_ENTRIES */

        /* check that static entries don't time out */
        etharp_remove_all();
        idx = etharp_find_addr(NULL, &adrs[ARP_TABLE_SIZE], &unused_ethaddr, &unused_ipaddr);
        fail_unless(idx == 0);

#if ETHARP_SUPPORT_STATIC_ENTRIES
        /* remove the first static entry */
        err = etharp_remove_static_entry(&adrs[ARP_TABLE_SIZE]);
        fail_unless(err == ERR_OK);
        idx = etharp_find_addr(NULL, &adrs[ARP_TABLE_SIZE], &unused_ethaddr, &unused_ipaddr);
        fail_unless(idx == -1);
        idx = etharp_find_addr(NULL, &adrs[ARP_TABLE_SIZE + 1], &unused_ethaddr, &unused_ipaddr);
        fail_unless(idx == -1);
#endif /* ETHARP_SUPPORT_STATIC_ENTRIES */

        udp_remove(pcb);
    }
}

END_TEST

/**
 * @brief 创建 ETHARP 模块的测试套件
 *
 * @details 套件名为 "ETHARP"，注册用例 test_etharp_table，并以
 *          etharp_setup()/etharp_teardown() 作为每个用例的前置与后置钩子。
 *
 * @return 新建的测试套件指针
 */
Suite *etharp_suite(void)
{
    TFun tests[] = {test_etharp_table};
    return create_suite("ETHARP", tests, sizeof(tests) / sizeof(TFun), etharp_setup, etharp_teardown);
}
