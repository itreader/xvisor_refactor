#include "test_udp.h"

#include "lwip/stats.h"
#include "lwip/udp.h"

#if !LWIP_STATS || !UDP_STATS || !MEMP_STATS
#error "This tests needs UDP- and MEMP-statistics enabled"
#endif

/**
 * @brief 释放 UDP PCB 全局链表中的所有 PCB
 *
 * @details 从 udp_pcbs 链表头开始逐个摘链并调用 udp_remove() 释放，
 *          最后断言 MEMP_UDP_PCB 统计的已用数量归零，确保测试之间
 *          不残留任何 UDP PCB。
 */
static void udp_remove_all(void)
{
    struct udp_pcb *pcb = udp_pcbs;
    struct udp_pcb *pcb2;

    while (pcb != NULL) {
        pcb2 = pcb;
        pcb  = pcb->next;
        udp_remove(pcb2);
    }

    fail_unless(lwip_stats.memp[MEMP_UDP_PCB].used == 0);
}

/**
 * @brief 测试用例执行前的前置钩子
 *
 * @details 调用 udp_remove_all() 清空 UDP PCB 链表与 MEMP_UDP_PCB 统计，
 *          让每个用例都从「没有任何 UDP PCB」的状态开始。
 */
static void udp_setup(void)
{
    udp_remove_all();
}

/**
 * @brief 测试用例执行后的后置钩子
 *
 * @details 与 udp_setup() 相同，再次调用 udp_remove_all() 回收用例
 *          可能遗留的 UDP PCB，避免污染后续用例。
 */
static void udp_teardown(void)
{
    udp_remove_all();
}

/**
 * @brief 用例：申请并释放一个 UDP PCB，校验 MEMP 统计
 *
 * @details 先断言当前没有已用 PCB，udp_new() 成功后 MEMP_UDP_PCB
 *          的 used 应为 1，udp_remove() 之后应回到 0。
 */
START_TEST(test_udp_new_remove)
{
    struct udp_pcb *pcb;
    LWIP_UNUSED_ARG(_i);

    fail_unless(lwip_stats.memp[MEMP_UDP_PCB].used == 0);

    pcb = udp_new();
    fail_unless(pcb != NULL);

    if (pcb != NULL) {
        fail_unless(lwip_stats.memp[MEMP_UDP_PCB].used == 1);
        udp_remove(pcb);
        fail_unless(lwip_stats.memp[MEMP_UDP_PCB].used == 0);
    }
}

END_TEST

/**
 * @brief 创建 UDP 模块的测试套件
 *
 * @details 套件名为 "UDP"，只注册用例 test_udp_new_remove，
 *          并以 udp_setup()/udp_teardown() 作为每个用例的
 *          前置与后置钩子。
 *
 * @return 新建的测试套件指针
 */
Suite *udp_suite(void)
{
    TFun tests[] = {
        test_udp_new_remove,
    };
    return create_suite("UDP", tests, sizeof(tests) / sizeof(TFun), udp_setup, udp_teardown);
}
