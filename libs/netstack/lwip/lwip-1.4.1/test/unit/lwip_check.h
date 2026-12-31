/**
 * @file lwip_check.h
 * @brief lwIP 单元测试公共头文件，提供 check 断言宏与测试套件构造辅助
 */

#ifndef __LWIP_CHECK_H__
#define __LWIP_CHECK_H__

#include <check.h>
#include <config.h>
#include <stdlib.h>

#define FAIL_RET()                                                                                                                                   \
    do {                                                                                                                                             \
        fail();                                                                                                                                      \
        return;                                                                                                                                      \
    } while (0)
#define EXPECT(x) fail_unless(x)
#define EXPECT_RET(x)                                                                                                                                \
    do {                                                                                                                                             \
        fail_unless(x);                                                                                                                              \
        if (!(x)) {                                                                                                                                  \
            return;                                                                                                                                  \
        }                                                                                                                                            \
    } while (0)
#define EXPECT_RETX(x, y)                                                                                                                            \
    do {                                                                                                                                             \
        fail_unless(x);                                                                                                                              \
        if (!(x)) {                                                                                                                                  \
            return y;                                                                                                                                \
        }                                                                                                                                            \
    } while (0)
#define EXPECT_RETNULL(x) EXPECT_RETX(x, NULL)

/** typedef for a function returning a test suite */
typedef Suite *(suite_getter_fn)(void);

/**
 * @brief 按测试函数数组创建一个 check 测试套件
 *
 * @details 为 tests 中的每个测试函数单独创建一个名为 "Core" 的 TCase，
 *          在 setup 或 teardown 非空时为其注册夹具，最后把 TCase 加入套件。
 *
 * @param[in] name 套件名称
 * @param[in] tests 测试函数指针数组
 * @param[in] num_tests tests 数组中的元素个数
 * @param[in] setup 每个测试用例执行前的夹具函数，可为 NULL
 * @param[in] teardown 每个测试用例执行后的夹具函数，可为 NULL
 *
 * @return 新建的测试套件指针
 */
static Suite *create_suite(const char *name, TFun *tests, size_t num_tests, SFun setup, SFun teardown)
{
    size_t i;
    Suite *s = suite_create(name);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (i = 0; i < num_tests; i++) {
        /* Core test case */
        TCase *tc_core = tcase_create("Core");

        if ((setup != NULL) || (teardown != NULL)) {
            tcase_add_checked_fixture(tc_core, setup, teardown);
        }

        tcase_add_test(tc_core, tests[i]);
        suite_add_tcase(s, tc_core);
    }

    return s;
}

#endif /* __LWIP_CHECK_H__ */
