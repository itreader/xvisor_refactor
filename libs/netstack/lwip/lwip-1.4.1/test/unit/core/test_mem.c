/**
 * @file libs/netstack/lwip/lwip-1.4.1/test/unit/core/test_mem.c
 * @brief 中文简要说明
 */
#include "test_mem.h"

#include "lwip/mem.h"
#include "lwip/stats.h"

#if !LWIP_STATS || !MEM_STATS
#error "This tests needs MEM-statistics enabled"
#endif
#if LWIP_DNS
#error "This test needs DNS turned off (as it mallocs on init)"
#endif

/**
 * @brief MEM 测试的前置钩子（空实现）
 *
 * @details 本模块的用例只依赖 lwip_stats.mem 的统计值，且要求进入用例时
 *          used 为 0，因此不需要额外的全局状态初始化。
 */
static void mem_setup(void) {}

/**
 * @brief MEM 测试的后置钩子（空实现）
 *
 * @details 用例内部已经释放了全部内存并校验 used 归零，故无需额外清理。
 */
static void mem_teardown(void) {}

/* Test functions */

/**
 * @brief 用例：校验 mem_malloc/mem_trim/mem_free 及其统计
 *
 * @details 先断言初始 used 为 0；依次申请 SIZE1、SIZE2 两块内存并检查
 *          used 单调增长；对第一块调用 mem_trim() 缩短为 SIZE1_2；
 *          释放第二块后 used 应不大于 s2 - SIZE2；释放第一块后 used 归零。
 */
START_TEST(test_mem_one)
{
#define SIZE1   16
#define SIZE1_2 12
#define SIZE2   16
    void      *p1, *p2;
    mem_size_t s1, s2;
    LWIP_UNUSED_ARG(_i);

#if LWIP_DNS
    fail("This test needs DNS turned off (as it mallocs on init)");
#endif

    fail_unless(lwip_stats.mem.used == 0);

    p1 = mem_malloc(SIZE1);
    fail_unless(p1 != NULL);
    fail_unless(lwip_stats.mem.used >= SIZE1);
    s1 = lwip_stats.mem.used;

    p2 = mem_malloc(SIZE2);
    fail_unless(p2 != NULL);
    fail_unless(lwip_stats.mem.used >= SIZE2 + s1);
    s2 = lwip_stats.mem.used;

    mem_trim(p1, SIZE1_2);

    mem_free(p2);
    fail_unless(lwip_stats.mem.used <= s2 - SIZE2);

    mem_free(p1);
    fail_unless(lwip_stats.mem.used == 0);
}

END_TEST

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










Suite *mem_suite(void)
{
    TFun tests[] = {test_mem_one};
    return create_suite("MEM", tests, sizeof(tests) / sizeof(TFun), mem_setup, mem_teardown);
}
