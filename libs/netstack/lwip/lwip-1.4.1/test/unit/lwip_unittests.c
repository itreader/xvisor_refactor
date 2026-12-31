/**
 * @file lwip_unittests.c
 * @brief lwIP 单元测试入口，汇总并运行各模块测试套件
 */

#include "lwip_check.h"

#include "core/test_mem.h"
#include "etharp/test_etharp.h"
#include "tcp/test_tcp.h"
#include "tcp/test_tcp_oos.h"
#include "udp/test_udp.h"

#include "lwip/init.h"

/**
 * @brief 单元测试程序入口，运行全部 lwIP 测试套件
 *
 * @details 先调用 lwip_init() 初始化协议栈，再以 udp_suite 创建 SRunner，
 *          逐个追加其余套件，按编译选项设置 fork 策略后运行全部测试。
 *
 * @return 没有失败用例时返回 EXIT_SUCCESS，否则返回 EXIT_FAILURE
 *
 * @note 套件数组的个数用 sizeof(suites) / sizeof(void *) 计算，仅在
 *       函数指针与 void * 等宽时成立，属代码现状，本批仅登记不改。
 */
int main()
{
    int              number_failed;
    SRunner         *sr;
    size_t           i;
    suite_getter_fn *suites[] = {udp_suite, tcp_suite, tcp_oos_suite, mem_suite, etharp_suite};
    size_t           num      = sizeof(suites) / sizeof(void *);
    LWIP_ASSERT("No suites defined", num > 0);

    lwip_init();

    sr = srunner_create((suites[0])());

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (i = 1; i < num; i++) {
        srunner_add_suite(sr, ((suite_getter_fn *)suites[i])());
    }

#ifdef LWIP_UNITTESTS_NOFORK
    srunner_set_fork_status(sr, CK_NOFORK);
#endif
#ifdef LWIP_UNITTESTS_FORK
    srunner_set_fork_status(sr, CK_FORK);
#endif

    srunner_run_all(sr, CK_NORMAL);
    number_failed = srunner_ntests_failed(sr);
    srunner_free(sr);
    return (number_failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
