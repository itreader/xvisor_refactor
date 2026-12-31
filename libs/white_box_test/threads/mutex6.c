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
 * @file mutex6.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 互斥量递归锁计数测试（mutex6）
 *
 * This tests the lock count of a mutex. The mutex object should
 * count the number of times a thread has locked the mutex and
 * not fully release it for use by another thread until it has
 * been released the same number of times it was locked.
 *
 * This source has been largely adapted from Atomthreads Sources:
 * <atomthreads_source>/tests/mutex6.c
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

#define MODULE_DESC      "mutex6 test"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (WBOXTEST_IPRIORITY + 1)
#define MODULE_INIT      mutex6_init
#define MODULE_EXIT      mutex6_exit

/* Number of times to lock the mutex during test */
#define TEST_LOCK_CNT    250

/* Number of threads */
#define NUM_THREADS      1

/* Sleep delay in milliseconds */
#define SLEEP_MSECS      (VMM_THREAD_DEF_TIME_SLICE / 1000000ULL)

/* Global data */
static vmm_thread_t *workers[NUM_THREADS];
static DEFINE_MUTEX(mutex1);
static volatile int shared_data;

/**
 * @brief mutex6 工作线程入口
 *
 * @details 无限循环：获取 mutex1 后把 shared_data 置 1，再释放 mutex1。由于主线程递归持有该锁，worker 必须等全部计数释放后才能进入。
 *
 * @param[in] data 线程创建时传入的参数，此处解释为线程编号
 *
 * @return 不可达，线程在无限循环中运行
 */
static int mutex6_worker_thread_main(void *data)
{
    for (;;) {
        /* Acquire mutex */
        vmm_mutex_lock(&mutex1);

        /*
         * Set shared_data to signify that
         * we think we have the mutex
         */
        shared_data = 1;

        /* Release mutex */
        vmm_mutex_unlock(&mutex1);
    }

    return 0;
}

/**
 * @brief 执行 mutex6 测试主体
 *
 * @details 主线程连续加锁 mutex1 共 TEST_LOCK_CNT 次，启动 worker 后确认 shared_data 保持为 0；随后解锁 TEST_LOCK_CNT-1 次，确认仍持有锁、worker 仍被阻塞；最后一次解锁后确认 shared_data 变为 1；再尝试额外解锁一次，要求返回所有权错误。
 *
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 *
 * @return 所有检查项通过返回 VMM_OK；存在失败项返回 VMM_ERR_FAIL
 */
static int mutex6_do_test(vmm_char_device_t *cdev)
{
    int i, rc, failures = 0;

    /* Initialise the shared_data to zero */
    shared_data = 0;

    /* Acquire mutex */
    for (i = 0; i < TEST_LOCK_CNT; i++) {
        rc = vmm_mutex_lock(&mutex1);

        if (rc) {
            vmm_cdev_printf(cdev, "error: i=%d locking mutex error %d\n", i, rc);
            failures++;
            break;
        }
    }

    /* Start worker */
    vmm_threads_start(workers[0]);

    /*
     * The worker thread has now been thread and should block
     * on the mutex until we release it. We wait a while and
     * check that shared_data has not been modified.
     */
    for (i = 0; i < 4; i++) {
        /*
         * Sleep for a while to give the worker thread a
         * chance to modify shared_data, thought it shouldn't
         * until we release the mutex.
         */
        vmm_msleep(SLEEP_MSECS * 10);

        /*
         * Check shared data. The worker thread always
         * sets it to one.
         */
        if (shared_data != 0) {
            vmm_cdev_printf(cdev, "error: shared data modified\n");
            failures++;
        }
    }

    /*
     * Release the mutex TEST_LOCK_CNT-1 times, after which we
     * should still own the mutex (until we release one more time).
     */
    for (i = 0; i < TEST_LOCK_CNT - 1; i++) {
        rc = vmm_mutex_unlock(&mutex1);

        if (rc) {
            vmm_cdev_printf(cdev, "error: i=%d unlocking mutex error %d\n", i, rc);
            failures++;
            break;
        }
    }

    /* Check successful so far */
    if (failures == 0) {
        /*
         * Wait a little while then check that shared_data has
         * been modified.
         */
        vmm_msleep(SLEEP_MSECS * 10);

        /*
         * Check shared data. The worker thread always
         * sets it to one.
         */
        if (shared_data != 0) {
            vmm_cdev_printf(cdev, "error: shared data modified\n");
            failures++;
        }

        /*
         * Release the mutex one more time, after which we should no
         * longer own the mutex (and wake up the worker thread).
         */
        rc = vmm_mutex_unlock(&mutex1);

        if (rc) {
            vmm_cdev_printf(cdev, "error: unlocking mutex error %d\n", rc);
            failures++;
        }

        /*
         * Wait a little while then check that shared_data has
         * been modified.
         */
        vmm_msleep(SLEEP_MSECS * 10);

        /*
         * Check shared data. The worker thread always
         * sets it to one.
         */
        if (shared_data != 1) {
            vmm_cdev_printf(cdev, "error: shared data unmodified\n");
            failures++;
        }
    }

    /*
     * Finally attempt to release the mutex one more time, while
     * we no longer own the mutex. Either the worker thread will
     * have ownership of it, or no thread will have ownership.
     * In both cases we expect to get an ownership error when we
     * attempt to release it.
     */
    rc = vmm_mutex_unlock(&mutex1);

    if (rc == VMM_OK) {
        vmm_cdev_printf(cdev, "error: unlock worked fine\n");
        failures++;
    }

    /* Stop worker thread */
    vmm_threads_stop(workers[0]);

    return (failures) ? VMM_ERR_FAIL : 0;
}

/**
 * @brief 创建并运行 mutex6 测试
 *
 * @details 以当前优先级创建 1 个工作线程，执行测试后销毁。
 *
 * @param[in] test 当前白盒测试描述符，由框架传入（本测试未直接使用）
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 * @param[in] test_hcpu 测试绑定的宿主 CPU 编号
 *
 * @return 测试通过返回 VMM_OK；线程创建、绑定或测试失败时返回相应错误码
 */
static int mutex6_run(struct white_box_test *test, vmm_char_device_t *cdev, uint32_t test_hcpu)
{
    int     i, ret = VMM_OK;
    char    wname[VMM_FIELD_NAME_SIZE];
    uint8_t current_priority = vmm_scheduler_current_priority();

    /* Initialise global data */
    memset(workers, 0, sizeof(workers));

    /* Create worker threads */
    for (i = 0; i < NUM_THREADS; i++) {
        vmm_snprintf(wname, VMM_FIELD_NAME_SIZE, "mutex6_worker%d", i);
        workers[i] = vmm_threads_create(wname, mutex6_worker_thread_main, (void *)(uint64_t)i, current_priority, VMM_THREAD_DEF_TIME_SLICE);

        if (workers[i] == NULL) {
            ret = VMM_ERR_FAIL;
            goto destroy_workers;
        }
    }

    /* Do the test */
    ret = mutex6_do_test(cdev);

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

static struct white_box_test mutex6 = {
    .name = "mutex6",
    .run  = mutex6_run,
};

/**
 * @brief 注册 mutex6 测试
 *
 * @details 模块初始化时把测试描述符加入 "threads" 测试组，供 wboxtest 框架按组、按名或全部执行。
 *
 * @return wboxtest_register() 的返回值，VMM_OK 表示注册成功
 */
static int __init mutex6_init(void)
{
    return wboxtest_register("threads", &mutex6);
}

/**
 * @brief 注销 mutex6 测试
 *
 * @details 模块退出时从 "threads" 测试组移除测试描述符，并释放已空的测试组。
 */
static void __exit mutex6_exit(void)
{
    wboxtest_unregister(&mutex6);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
