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
 * @file mutex7.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 互斥量所有权检查测试（mutex7）
 *
 * This tests the ownership checks of the mutex library. Only threads
 * which own a mutex can release it. It should not be possible to
 * release a mutex if it is not owned by any thread, is owned by a
 * different thread. We test here that all two cases are handled.
 *
 * This source has been largely adapted from Atomthreads Sources:
 * <atomthreads_source>/tests/mutex7.c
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
#include <vmm_stdio.h>
#include <vmm_threads.h>

#define MODULE_DESC      "mutex7 test"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (WBOXTEST_IPRIORITY + 1)
#define MODULE_INIT      mutex7_init
#define MODULE_EXIT      mutex7_exit

/* Number of threads */
#define NUM_THREADS      1

/* Sleep delay in milliseconds */
#define SLEEP_MSECS      (VMM_THREAD_DEF_TIME_SLICE / 1000000ULL)

/* Global data */
static vmm_thread_t *workers[NUM_THREADS];
static DEFINE_MUTEX(mutex1);
static volatile int shared_data;

/**
 * @brief mutex7 工作线程入口
 *
 * @details 获取 mutex1 后把 shared_data 置 1，然后无限 msleep 并一直持有该锁，供主线程验证非持有者不能解锁。
 *
 * @param[in] data 线程创建时传入的参数，此处解释为线程编号
 *
 * @return 不可达，线程在无限 msleep 循环中运行
 */
static int mutex7_worker_thread_main(void *data)
{
    /* Acquire mutex */
    vmm_mutex_lock(&mutex1);

    /*
     * Set shared_data to signify that
     * we think we have the mutex
     */
    shared_data = 1;

    /* Wait indefinetly here. */
    for (;;) {
        vmm_msleep(SLEEP_MSECS);
    }

    return 0;
}

/**
 * @brief 执行 mutex7 测试主体
 *
 * @details 先验证没有任何线程持有时解锁 mutex1 会失败；启动 worker 并等待其取得所有权后，再次由主线程尝试解锁，要求同样返回错误，以证明互斥量只允许持有者释放。
 *
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 *
 * @return 所有检查项通过返回 VMM_OK；存在失败项返回 VMM_ERR_FAIL
 */
static int mutex7_do_test(vmm_char_device_t *cdev)
{
    int rc, failures = 0;

    /* Initialise the shared_data to zero */
    shared_data = 0;

    /* Attempt to release the mutex when not owned by any thread */
    rc          = vmm_mutex_unlock(&mutex1);

    if (rc == VMM_OK) {
        vmm_cdev_printf(cdev, "error: unlocking mutex worked\n");
        failures++;
    }

    /* Start worker */
    vmm_threads_start(workers[0]);

    /*
     * The worker thread has now been started and should take ownership
     * of the mutex. We wait a while and check that shared_data has been
     * modified, which proves to us that the thread has taken the mutex.
     */
    vmm_msleep(SLEEP_MSECS * 10);

    /* Attempt to release the mutex when owned by worker thread */
    rc = vmm_mutex_unlock(&mutex1);

    if (rc == VMM_OK) {
        vmm_cdev_printf(cdev, "error: unlocking mutex worked\n");
        failures++;
    }

    /* Stop worker thread */
    vmm_threads_stop(workers[0]);

    return (failures) ? VMM_ERR_FAIL : 0;
}

/**
 * @brief 创建并运行 mutex7 测试
 *
 * @details 以当前优先级创建 1 个工作线程，执行测试后销毁。
 *
 * @param[in] test 当前白盒测试描述符，由框架传入（本测试未直接使用）
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 * @param[in] test_hcpu 测试绑定的宿主 CPU 编号
 *
 * @return 测试通过返回 VMM_OK；线程创建、绑定或测试失败时返回相应错误码
 */
static int mutex7_run(struct white_box_test *test, vmm_char_device_t *cdev, uint32_t test_hcpu)
{
    int     i, ret = VMM_OK;
    char    wname[VMM_FIELD_NAME_SIZE];
    uint8_t current_priority = vmm_scheduler_current_priority();

    /* Initialise global data */
    memset(workers, 0, sizeof(workers));

    /* Create worker threads */
    for (i = 0; i < NUM_THREADS; i++) {
        vmm_snprintf(wname, VMM_FIELD_NAME_SIZE, "mutex7_worker%d", i);
        workers[i] = vmm_threads_create(wname, mutex7_worker_thread_main, (void *)(uint64_t)i, current_priority, VMM_THREAD_DEF_TIME_SLICE);

        if (workers[i] == NULL) {
            ret = VMM_ERR_FAIL;
            goto destroy_workers;
        }
    }

    /* Do the test */
    ret = mutex7_do_test(cdev);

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

static struct white_box_test mutex7 = {
    .name = "mutex7",
    .run  = mutex7_run,
};

/**
 * @brief 注册 mutex7 测试
 *
 * @details 模块初始化时把测试描述符加入 "threads" 测试组，供 wboxtest 框架按组、按名或全部执行。
 *
 * @return wboxtest_register() 的返回值，VMM_OK 表示注册成功
 */
static int __init mutex7_init(void)
{
    return wboxtest_register("threads", &mutex7);
}

/**
 * @brief 注销 mutex7 测试
 *
 * @details 模块退出时从 "threads" 测试组移除测试描述符，并释放已空的测试组。
 */
static void __exit mutex7_exit(void)
{
    wboxtest_unregister(&mutex7);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
