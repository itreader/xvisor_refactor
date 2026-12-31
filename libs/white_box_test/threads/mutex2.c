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
 * @file mutex2.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 互斥量 API 错误路径测试（mutex2）
 *
 * This test exercises various mutex APIs including forcing the various
 * error indications which can be returned from the APIs to ensure that
 * handling for these corner cases have been correctly implemented.
 *
 * This source has been largely adapted from Atomthreads Sources:
 * <atomthreads_source>/tests/mutex2.c
 *
 * For more info visit: http://atomthreads.com
 */

#include <libs/stringlib.h>
#include <libs/white_box_test.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_mutex.h>
#include <vmm_scheduler.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_threads.h>

#define MODULE_DESC      "mutex2 test"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (WBOXTEST_IPRIORITY + 1)
#define MODULE_INIT      mutex2_init
#define MODULE_EXIT      mutex2_exit

/* Number of threads */
#define NUM_THREADS      1

/* Sleep delay in milliseconds */
#define SLEEP_MSECS      (VMM_THREAD_DEF_TIME_SLICE / 1000000ULL)

/* Global data */
static vmm_thread_t *workers[NUM_THREADS];
static DEFINE_MUTEX(m1);
static DEFINE_MUTEX(m2);

/**
 * @brief mutex2 工作线程入口
 *
 * @details 获取互斥量 m2 后进入无限 msleep 循环，长期持有 m2，使主线程能够验证带超时加锁、非阻塞加锁和解锁所有权等错误路径。
 *
 * @param[in] data 线程创建时传入的参数，此处解释为线程编号
 *
 * @return 获取 m2 失败时返回错误码；成功获取后不再返回
 */
static int mutex2_worker_thread_main(void *data)
{
    int rc;

    rc = vmm_mutex_lock(&m2);

    if (rc) {
        return rc;
    }

    while (1) {
        vmm_msleep(SLEEP_MSECS);
    }

    return 0;
}

/**
 * @brief 执行 mutex2 测试主体
 *
 * @details 启动唯一的 worker 并忙等其成为 m2 的持有者；随后依次验证：带超时加锁返回 VMM_ERR_TIMEDOUT、trylock 返回非 0、解锁未持有的 m1 失败、同一线程可连续加锁 m1 十次并解锁十次、额外解锁失败。每个不符合预期的返回值都打印错误并累加 failures。
 *
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 *
 * @return 所有检查项通过返回 VMM_OK；存在失败项返回 VMM_ERR_FAIL
 */
static int mutex2_do_test(vmm_char_device_t *cdev)
{
    int      i, rc, failures = 0;
    uint64_t timeout;

    /* Start workers */
    vmm_threads_start(workers[0]);

    /* Wait till worker0 acquired m2 */
    while (vmm_mutex_owner(&m2) != workers[0]->vcpu_on_thread) {
        vmm_msleep(SLEEP_MSECS);
    }

    /* Try to lock m2 with timeout (This should timeout) */
    timeout = SLEEP_MSECS * 1000000LL;
    rc      = vmm_mutex_lock_timeout(&m2, &timeout);

    if (rc != VMM_ERR_TIMEDOUT) {
        vmm_cdev_printf(cdev, "error: did not get mutex lock timeout\n");
        failures++;
    }

    /* Try to lock m2 using non-blocking API (This should fail) */
    rc = vmm_mutex_trylock(&m2);

    if (rc != 0) {
        vmm_cdev_printf(cdev, "error: mutex trylock should fail\n");
        failures++;
    }

    /* Try to unlock m2 (This should fail) */
    rc = vmm_mutex_unlock(&m1);

    if (rc == VMM_OK) {
        vmm_cdev_printf(cdev, "error: mutex unlock on unowned mutex passed\n");
        failures++;
    }

    /* Lock m1 multiple times using blocking API (This should pass) */
    for (i = 0; i < 10; i++) {
        rc = vmm_mutex_lock(&m1);

        if (rc != VMM_OK) {
            vmm_cdev_printf(cdev, "error: mutex lock failed i=%d\n", i);
            failures++;
        }
    }

    /* Unlock m1 multiple times using blocking API (This should pass) */
    for (i = 0; i < 10; i++) {
        rc = vmm_mutex_unlock(&m1);

        if (rc != VMM_OK) {
            vmm_cdev_printf(cdev, "error: mutex unlock failed i=%d\n", i);
            failures++;
        }
    }

    /* Unlock m1 one more time (This should fail) */
    rc = vmm_mutex_unlock(&m1);

    if (rc == VMM_OK) {
        vmm_cdev_printf(cdev, "error: additional mutex unlock passed\n");
        failures++;
    }

    /* Stop workers */
    vmm_threads_stop(workers[0]);

    return (failures) ? VMM_ERR_FAIL : 0;
}

/**
 * @brief 创建并运行 mutex2 测试
 *
 * @details 以当前优先级创建 1 个工作线程并绑定到 test_hcpu，执行测试后销毁线程。
 *
 * @param[in] test 当前白盒测试描述符，由框架传入（本测试未直接使用）
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 * @param[in] test_hcpu 测试绑定的宿主 CPU 编号
 *
 * @return 测试通过返回 VMM_OK；线程创建、绑定或测试失败时返回相应错误码
 */
static int mutex2_run(struct white_box_test *test, vmm_char_device_t *cdev, uint32_t test_hcpu)
{
    int                  i, ret = VMM_OK;
    char                 wname[VMM_FIELD_NAME_SIZE];
    uint8_t              current_priority = vmm_scheduler_current_priority();
    const vmm_cpumask_t *cpu_mask         = vmm_cpumask_of(test_hcpu);

    /* Initialise global data */
    memset(workers, 0, sizeof(workers));

    /* Create worker threads */
    for (i = 0; i < NUM_THREADS; i++) {
        vmm_snprintf(wname, VMM_FIELD_NAME_SIZE, "mutex2_worker%d", i);
        workers[i] = vmm_threads_create(wname, mutex2_worker_thread_main, (void *)(uint64_t)i, current_priority, VMM_THREAD_DEF_TIME_SLICE);

        if (workers[i] == NULL) {
            ret = VMM_ERR_FAIL;
            goto destroy_workers;
        }

        vmm_threads_set_affinity(workers[i], cpu_mask);
    }

    /* Do the test */
    ret = mutex2_do_test(cdev);

    /* Destroy worker threads */
destroy_workers:

    for (i = 0; i < NUM_THREADS; i++) {
        if (workers[i]) {
            vmm_threads_destroy(workers[i]);
            workers[i] = NULL;
        }
    }

    return ret;
}

static struct white_box_test mutex2 = {
    .name = "mutex2",
    .run  = mutex2_run,
};

/**
 * @brief 注册 mutex2 测试
 *
 * @details 模块初始化时把测试描述符加入 "threads" 测试组，供 wboxtest 框架按组、按名或全部执行。
 *
 * @return wboxtest_register() 的返回值，VMM_OK 表示注册成功
 */
static int __init mutex2_init(void)
{
    return wboxtest_register("threads", &mutex2);
}

/**
 * @brief 注销 mutex2 测试
 *
 * @details 模块退出时从 "threads" 测试组移除测试描述符，并释放已空的测试组。
 */
static void __exit mutex2_exit(void)
{
    wboxtest_unregister(&mutex2);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
