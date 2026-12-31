/**
 * Copyright (c) 2016 Anup Patel.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file wboxtest.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief white-box 测试框架实现（测试组与测试的注册、遍历和执行）
 */

#include <libs/stringlib.h>
#include <libs/white_box_test.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_virtual_address_pool.h>
#include <vmm_macros.h>
#include <vmm_modules.h>
#include <vmm_mutex.h>
#include <vmm_smp.h>
#include <vmm_timer.h>

#define MODULE_DESC      "white-box testing library"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY WBOXTEST_IPRIORITY
#define MODULE_INIT      wboxtest_init
#define MODULE_EXIT      wboxtest_exit

struct wboxtest_control {
    vmm_mutex_t   lock;
    double_list_t group_list;
};

static struct wboxtest_control wtc;

/**
 * @brief 在测试组链表中按名称查找测试组
 *
 * @details 仅在调用者已持有 wtc.lock 时使用；对 group_list 做线性遍历，使用 strncmp 按 group->name 的固定长度比较。
 *
 * @param[in] group_name 待查找的测试组名称，为 NULL 时直接返回 NULL
 *
 * @return 找到匹配的测试组返回其指针，否则返回 NULL
 */
static struct wboxtest_group *__wboxtest_group_find(const char *group_name)
{
    bool                   found;
    struct wboxtest_group *group = NULL;

    if (!group_name) {
        return NULL;
    }

    found = FALSE;
    list_for_each_entry(group, &wtc.group_list, head)
    {
        if (!strncmp(group->name, group_name, sizeof(group->name))) {
            found = TRUE;
            break;
        }
    }

    return (found) ? group : NULL;
}

/**
 * @brief 在指定测试组内按名称查找测试
 *
 * @details 仅在调用者已持有 wtc.lock 时使用；遍历 group->test_list，按 test->name 的固定长度做 strncmp 比较。
 *
 * @param[in] group 目标测试组指针，为 NULL 时返回 NULL
 * @param[in] name 待查找的测试名称，为 NULL 时返回 NULL
 *
 * @return 找到匹配的测试返回其指针，否则返回 NULL
 */
static struct white_box_test *__wboxtest_find(struct wboxtest_group *group, const char *name)
{
    bool                   found;
    struct white_box_test *test = NULL;

    if (!group || !name) {
        return NULL;
    }

    found = FALSE;
    list_for_each_entry(test, &group->test_list, head)
    {
        if (!strncmp(test->name, name, sizeof(test->name))) {
            found = TRUE;
            break;
        }
    }

    return (found) ? test : NULL;
}

/**
 * @brief 把一个测试加入指定测试组
 *
 * @details 调用者必须持有 wtc.lock。组不存在时先分配并初始化组（名称、计数、链表），随后按名称检查组内是否已有同名测试：已存在返回 VMM_ERR_EXIST，否则初始化测试节点、回填所属组并追加到组链表尾部，同时递增组内测试计数。
 *
 * @param[in] group_name 目标测试组名称，非空
 * @param[in] test 待注册的测试描述符，必须提供 run 回调
 *
 * @return 成功返回 VMM_OK；参数非法返回 VMM_ERR_INVALID；分配组失败返回 VMM_ERR_NOMEM；同名测试已存在返回 VMM_ERR_EXIST
 */
int __wboxtest_group_add_test(const char *group_name, struct white_box_test *test)
{
    struct white_box_test *t;
    struct wboxtest_group *group;

    if (!group_name || !test || !test->run) {
        return VMM_ERR_INVALID;
    }

    group = __wboxtest_group_find(group_name);

    if (!group) {
        group = vmm_zalloc(sizeof(*group));

        if (!group) {
            return VMM_ERR_NOMEM;
        }

        INIT_LIST_HEAD(&group->head);
        strlcpy(group->name, group_name, sizeof(group->name));
        group->test_count = 0;
        INIT_LIST_HEAD(&group->test_list);

        list_add_tail(&group->head, &wtc.group_list);
    }

    t = __wboxtest_find(group, test->name);

    if (t) {
        return VMM_ERR_EXIST;
    }

    INIT_LIST_HEAD(&test->head);
    test->group = group;

    list_add_tail(&test->head, &group->test_list);
    group->test_count++;

    return VMM_OK;
}

/**
 * @brief 从所属测试组移除一个测试
 *
 * @details 先按 test->name 在组内查找已注册节点；找到后清空 test->group、摘除链表节点并递减组内计数。组内计数归零时，把组从全局链表摘除并释放组内存。
 *
 * @param[in,out] test 待移除的测试描述符；为 NULL 或未归属任何组时直接返回
 *
 * @note 函数按名称查出节点 t，却摘除传入 test 的链表节点；若传入同名但不同指针的描述符，list_del() 会作用于未入链的节点并破坏链表。属代码现状，本批仅登记不改。
 */
void __wboxtest_group_del_test(struct white_box_test *test)
{
    struct white_box_test *t;
    struct wboxtest_group *group;

    if (!test || !test->group) {
        return;
    }

    group = test->group;

    t     = __wboxtest_find(group, test->name);

    if (!t) {
        return;
    }

    test->group = NULL;

    list_del(&test->head);
    group->test_count--;

    if (!group->test_count) {
        list_del(&group->head);
        vmm_free(group);
    }
}

/**
 * @brief 执行单个测试并统计结果与资源泄漏
 *
 * @details 先打印起始信息并调用可选的 setup 回调；随后循环 iterations 次调用 run 回调，逐次打印 passed/failed 并累计失败次数；最后调用可选的 cleanup 回调。执行前后分别采样虚拟地址池空闲页数、普通堆与 DMA 堆空闲字节数，差值非零时打印泄漏提示，并输出总耗时、失败次数与最终结论。
 *
 * @param[in] test 待执行的测试描述符，run 回调必须存在
 * @param[in] test_hcpu 执行测试的宿主 CPU 编号，原样传给 setup/run
 * @param[in] cdev 用于输出测试过程与结果的字符设备
 * @param[in] iterations run 回调的重复执行次数
 *
 * @return 所有迭代均成功返回 VMM_OK；只要有一次迭代失败返回 VMM_ERR_FAIL
 *
 * @note setup 回调失败时仅打印错误，不计入 fail_count，也不影响最终返回值；后续 run 仍会照常执行。属代码现状，本批仅登记不改。
 */
int __wboxtest_run_test(struct white_box_test *test, uint32_t test_hcpu, vmm_char_device_t *cdev, uint32_t iterations)
{
    int            rc;
    uint64_t       leak;
    uint32_t       iter, fail_count = 0;
    uint64_t       tstamp = vmm_timer_timestamp();
    uint32_t       vp     = vmm_host_virtual_address_pool_free_page_count();
    virtual_size_t nh     = vmm_normal_heap_free_size();
    virtual_size_t dh     = vmm_dma_heap_free_size();

    vmm_cdev_printf(cdev, "white_box_test: test=%s test_hcpu=%d start\n", test->name, test_hcpu);

    if (test->setup) {
        rc = test->setup(test, cdev, test_hcpu);

        if (rc) {
            vmm_cdev_printf(
                cdev,
                "white_box_test: test=%s setup failed "
                "(error %d)\n",
                test->name, rc);
        }
    }

    for (iter = 0; iter < iterations; iter++) {
        rc = test->run(test, cdev, test_hcpu);

        if (rc) {
            fail_count++;
        }

        vmm_cdev_printf(
            cdev,
            "white_box_test: test=%s iteration=%d %s"
            " (error %d)\n",
            test->name, iter, (rc) ? "failed" : "passed", rc);
    }

    if (test->cleanup) {
        test->cleanup(test, cdev);
    }

    leak = vp - vmm_host_virtual_address_pool_free_page_count();

    if (leak) {
        vmm_cdev_printf(cdev, "white_box_test: test=%s virtual_address_pool leakage %lu pages\n", test->name, leak);
    }

    leak = nh - vmm_normal_heap_free_size();

    if (leak) {
        vmm_cdev_printf(cdev, "white_box_test: test=%s normal heap leakage %lu bytes\n", test->name, leak);
    }

    leak = dh - vmm_dma_heap_free_size();

    if (leak) {
        vmm_cdev_printf(cdev, "white_box_test: test=%s dma heap leakage %lu bytes\n", test->name, leak);
    }

    vmm_cdev_printf(cdev, "white_box_test: test=%s time taken %" PRIu64 " nanoseconds\n", test->name, vmm_timer_timestamp() - tstamp);
    vmm_cdev_printf(cdev, "white_box_test: test=%s failures %d out of %d\n", test->name, fail_count, iterations);
    vmm_cdev_printf(cdev, "white_box_test: test=%s %s\n", test->name, (fail_count) ? "failed" : "passed");

    return (fail_count) ? VMM_ERR_FAIL : VMM_OK;
}

/**
 * @brief 遍历所有测试组并回调
 *
 * @details 在持有 wtc.lock 的情况下遍历全局测试组链表，对每个组调用一次 iter 回调。
 *
 * @param[in] iter 遍历回调，参数为当前组与用户数据；为 NULL 时直接返回
 * @param[in] data 透传给回调的用户数据
 */
void wboxtest_group_iterate(void (*iter)(struct wboxtest_group *group, void *data), void *data)
{
    struct wboxtest_group *group;

    if (!iter) {
        return;
    }

    vmm_mutex_lock(&wtc.lock);
    list_for_each_entry(group, &wtc.group_list, head)
    {
        iter(group, data);
    }
    vmm_mutex_unlock(&wtc.lock);
}

VMM_ERR_XPORT_SYMBOL(wboxtest_group_iterate);

/**
 * @brief 遍历所有测试组内的全部测试并回调
 *
 * @details 在持有 wtc.lock 的情况下做组与测试的两层遍历，对每个测试调用一次 iter 回调。
 *
 * @param[in] iter 遍历回调，参数为当前测试与用户数据；为 NULL 时直接返回
 * @param[in] data 透传给回调的用户数据
 */
void wboxtest_iterate(void (*iter)(struct white_box_test *test, void *data), void *data)
{
    struct white_box_test *test;
    struct wboxtest_group *group;

    if (!iter) {
        return;
    }

    vmm_mutex_lock(&wtc.lock);
    list_for_each_entry(group, &wtc.group_list, head)
    {
        list_for_each_entry(test, &group->test_list, head)
        {
            iter(test, data);
        }
    }
    vmm_mutex_unlock(&wtc.lock);
}

VMM_ERR_XPORT_SYMBOL(wboxtest_iterate);

struct wboxtest_run_groups_args {
    vmm_char_device_t *cdev;
    uint32_t           iterations;
    uint32_t           test_hcpu;
    const char        *group_name;
};

/**
 * @brief 按组名过滤并执行匹配的测试
 *
 * @details 作为 wboxtest_iterate() 的回调使用：比较测试所属组名与 args->group_name，不匹配则跳过，匹配则调用 __wboxtest_run_test() 执行。
 *
 * @param[in] test 当前遍历到的测试描述符
 * @param[in] data 指向 struct wboxtest_run_groups_args 的参数块
 */
static void wboxtest_run_groups_iter(struct white_box_test *test, void *data)
{
    struct wboxtest_run_groups_args *args  = data;
    struct wboxtest_group           *group = test->group;

    /* skip if group name does not match */
    if (strncmp(group->name, args->group_name, sizeof(group->name))) {
        return;
    }

    __wboxtest_run_test(test, args->test_hcpu, args->cdev, args->iterations);
}

/**
 * @brief 运行指定名称的若干测试组
 *
 * @details 以当前宿主 CPU 号作为 test_hcpu，对 group_names 中的每个非空组名构造参数并调用 wboxtest_iterate()，由回调筛选并执行该组内全部测试。
 *
 * @param[in] cdev 用于输出测试结果的字符设备
 * @param[in] iterations 每个测试的重复执行次数
 * @param[in] group_count 组名数组长度，小于等于 0 时直接返回
 * @param[in] group_names 组名字符串数组，元素可为 NULL（跳过）
 */
void wboxtest_run_groups(vmm_char_device_t *cdev, uint32_t iterations, int group_count, char **group_names)
{
    int                             g;
    uint32_t                        test_hcpu = vmm_smp_processor_id();
    struct wboxtest_run_groups_args args;

    if (!group_names || (group_count <= 0)) {
        return;
    }

    for (g = 0; g < group_count; g++) {
        if (!group_names[g]) {
            continue;
        }

        args.cdev       = cdev;
        args.iterations = iterations;
        args.test_hcpu  = test_hcpu;
        args.group_name = group_names[g];
        wboxtest_iterate(wboxtest_run_groups_iter, &args);
    }
}

VMM_ERR_XPORT_SYMBOL(wboxtest_run_groups);

struct wboxtest_run_tests_args {
    vmm_char_device_t *cdev;
    uint32_t           iterations;
    uint32_t           test_hcpu;
    const char        *test_name;
};

/**
 * @brief 按测试名过滤并执行匹配的测试
 *
 * @details 作为 wboxtest_iterate() 的回调使用：比较测试名与 args->test_name，不匹配则跳过，匹配则调用 __wboxtest_run_test() 执行。
 *
 * @param[in] test 当前遍历到的测试描述符
 * @param[in] data 指向 struct wboxtest_run_tests_args 的参数块
 */
static void wboxtest_run_tests_iter(struct white_box_test *test, void *data)
{
    struct wboxtest_run_tests_args *args = data;

    /* skip if test name does not match */
    if (strncmp(test->name, args->test_name, sizeof(test->name))) {
        return;
    }

    __wboxtest_run_test(test, args->test_hcpu, args->cdev, args->iterations);
}

/**
 * @brief 运行指定名称的若干测试
 *
 * @details 以当前宿主 CPU 号作为 test_hcpu，对 test_names 中的每个非空测试名构造参数并调用 wboxtest_iterate()，由回调筛选并执行同名测试。
 *
 * @param[in] cdev 用于输出测试结果的字符设备
 * @param[in] iterations 每个测试的重复执行次数
 * @param[in] test_count 测试名数组长度，小于等于 0 时直接返回
 * @param[in] test_names 测试名字符串数组，元素可为 NULL（跳过）
 */
void wboxtest_run_tests(vmm_char_device_t *cdev, uint32_t iterations, int test_count, char **test_names)
{
    int                            t;
    uint32_t                       test_hcpu = vmm_smp_processor_id();
    struct wboxtest_run_tests_args args;

    if (!test_names || (test_count <= 0)) {
        return;
    }

    for (t = 0; t < test_count; t++) {
        if (!test_names[t]) {
            continue;
        }

        args.cdev       = cdev;
        args.iterations = iterations;
        args.test_hcpu  = test_hcpu;
        args.test_name  = test_names[t];
        wboxtest_iterate(wboxtest_run_tests_iter, &args);
    }
}

VMM_ERR_XPORT_SYMBOL(wboxtest_run_tests);

struct wboxtest_run_all_args {
    vmm_char_device_t *cdev;
    uint32_t           iterations;
    uint32_t           test_hcpu;
};

/**
 * @brief 执行遍历到的单个测试
 *
 * @details 作为 wboxtest_iterate() 的回调使用，直接以参数块中的配置调用 __wboxtest_run_test()。
 *
 * @param[in] test 当前遍历到的测试描述符
 * @param[in] data 指向 struct wboxtest_run_all_args 的参数块
 */
static void wboxtest_run_all_iter(struct white_box_test *test, void *data)
{
    struct wboxtest_run_all_args *args = data;

    __wboxtest_run_test(test, args->test_hcpu, args->cdev, args->iterations);
}

/**
 * @brief 运行所有已注册的测试
 *
 * @details 以当前宿主 CPU 号作为 test_hcpu，遍历全部测试并逐个执行。
 *
 * @param[in] cdev 用于输出测试结果的字符设备
 * @param[in] iterations 每个测试的重复执行次数
 */
void wboxtest_run_all(vmm_char_device_t *cdev, uint32_t iterations)
{
    struct wboxtest_run_all_args args;

    args.cdev       = cdev;
    args.iterations = iterations;
    args.test_hcpu  = vmm_smp_processor_id();
    wboxtest_iterate(wboxtest_run_all_iter, &args);
}

VMM_ERR_XPORT_SYMBOL(wboxtest_run_all);

/**
 * @brief 注册一个白盒测试（加锁入口）
 *
 * @details 获取全局互斥量 wtc.lock 后调用 __wboxtest_group_add_test()，完成后释放锁。
 *
 * @param[in] group_name 目标测试组名称
 * @param[in] test 待注册的测试描述符
 *
 * @return 成功返回 VMM_OK，否则返回底层添加函数的错误码
 */
int wboxtest_register(const char *group_name, struct white_box_test *test)
{
    int rc;

    vmm_mutex_lock(&wtc.lock);
    rc = __wboxtest_group_add_test(group_name, test);
    vmm_mutex_unlock(&wtc.lock);

    return rc;
}

VMM_ERR_XPORT_SYMBOL(wboxtest_register);

/**
 * @brief 注销一个白盒测试（加锁入口）
 *
 * @details 获取全局互斥量 wtc.lock 后调用 __wboxtest_group_del_test()，完成后释放锁。
 *
 * @param[in] test 待注销的测试描述符
 */
void wboxtest_unregister(struct white_box_test *test)
{
    vmm_mutex_lock(&wtc.lock);
    __wboxtest_group_del_test(test);
    vmm_mutex_unlock(&wtc.lock);
}

VMM_ERR_XPORT_SYMBOL(wboxtest_unregister);

/**
 * @brief 初始化白盒测试框架
 *
 * @details 清空全局控制块 wtc，初始化互斥量与测试组链表头，使框架可以接受测试注册。
 *
 * @return 恒返回 VMM_OK
 */
static int __init wboxtest_init(void)
{
    memset(&wtc, 0, sizeof(wtc));

    INIT_MUTEX(&wtc.lock);
    INIT_LIST_HEAD(&wtc.group_list);

    return VMM_OK;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit wboxtest_exit(void)
{
    /* Nothing to do here. */
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
