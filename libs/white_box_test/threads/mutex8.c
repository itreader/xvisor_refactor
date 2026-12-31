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
 * @file mutex8.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 线程销毁时自动释放互斥量测试（mutex8）
 *
 * This test verifies the mutex release on thread destroy, by destroying
 * a thread having a mutex on which multiple threads are blocking, and
 * checking that all three are woken up.
 *
 * This source has been largely adapted from Atomthreads Sources:
 * <atomthreads_source>/tests/mutex8.c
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

#define MODULE_DESC      "mutex8 test"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (WBOXTEST_IPRIORITY + 1)
#define MODULE_INIT      mutex8_init
#define MODULE_EXIT      mutex8_exit

/* Number of threads */
#define NUM_THREADS      4

/* Sleep delay in milliseconds */
#define SLEEP_MSECS      (VMM_THREAD_DEF_TIME_SLICE / 1000000ULL)

/* Global data */
static vmm_thread_t *workers[NUM_THREADS];
static DEFINE_MUTEX(mutex1);
static volatile int shared_data[NUM_THREADS];

/**
 * @brief mutex8 工作线程入口
 *
 * @details 获取 mutex1 后置位 shared_data[thread_id]。编号 0 的线程跳过解锁并原地忙等，以模拟持有锁的线程被销毁；其余线程正常解锁后也原地忙等。
 *
 * @param[in] data 线程创建时传入的参数，此处解释为线程编号
 *
 * @return 不可达，线程在无限循环中运行
 */
static int mutex8_worker_thread_main(void *data)
{
    /* Pull out thread ID */
    int thread_id = (int)(uint64_t)data;

    /* Acquire mutex */
    vmm_mutex_lock(&mutex1);

    /*
     * Set shared_data to signify that
     * we think we have the mutex
     */
    shared_data[thread_id] = 1;

    /* Release mutex */
    if (thread_id == 0) {
        goto skip_unlock;
    }

    vmm_mutex_unlock(&mutex1);

skip_unlock:

    /* Wait indefinetly here. */
    for (;;) {
    }

    return 0;
}

/**
 * @brief 执行 mutex8 测试主体
 *
 * @details 先启动 worker0 并确认其取得 mutex1；再启动 worker1/2/3，使三者阻塞在 mutex1 上；随后销毁 worker0，依赖线程销毁流程自动释放互斥量并唤醒等待者；最后检查 worker1/2/3 的共享标志均已置位，证明三者都被唤醒并取得过锁。
 *
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 *
 * @return 所有检查项通过返回 VMM_OK；存在失败项返回 VMM_ERR_FAIL
 */
static int mutex8_do_test(vmm_char_device_t *cdev)
{
    int failures   = 0;

    /* Initialise the shared_data to zero */
    shared_data[0] = 0;
    shared_data[1] = 0;
    shared_data[2] = 0;
    shared_data[3] = 0;

    /* Start worker0 */
    vmm_threads_start(workers[0]);

    /*
     * The worker0 thread has now been started and should take ownership
     * of the mutex. We wait a while and check that shared_data has been
     * modified, which proves to us that the thread has taken the mutex.
     */
    vmm_msleep(SLEEP_MSECS * 10);

    /* Check shared data for worker0. It should be one. */
    if (shared_data[0] != 1) {
        vmm_cdev_printf(cdev, "error: worker0 shared data unmodified\n");
        failures++;
    }

    /* Start worker1, worker2, and worker3 */
    vmm_threads_start(workers[1]);
    vmm_threads_start(workers[2]);
    vmm_threads_start(workers[3]);

    /* Wait for worker1, worker2, and worker3 to block */
    vmm_msleep(SLEEP_MSECS * 10);

    /* Destroy worker0 thread so that mutex is automatically released */
    vmm_threads_destroy(workers[0]);
    workers[0] = NULL;

    /* Wait for worker1, worker2, and worker3 to update shared data */
    vmm_msleep(SLEEP_MSECS * 10);

    /* Check shared data for worker1. It should be one. */
    if (shared_data[1] != 1) {
        vmm_cdev_printf(cdev, "error: worker1 shared data unmodified\n");
        failures++;
    }

    /* Check shared data for worker2. It should be one. */
    if (shared_data[2] != 1) {
        vmm_cdev_printf(cdev, "error: worker2 shared data unmodified\n");
        failures++;
    }

    /* Check shared data for worker3. It should be one. */
    if (shared_data[3] != 1) {
        vmm_cdev_printf(cdev, "error: worker3 shared data unmodified\n");
        failures++;
    }

    /* Stop worker1, worker2, and worker3 */
    vmm_threads_stop(workers[1]);
    vmm_threads_stop(workers[2]);
    vmm_threads_stop(workers[3]);

    return (failures) ? VMM_ERR_FAIL : 0;
}

/**
 * @brief 创建并运行 mutex8 测试
 *
 * @details 以当前优先级创建 4 个工作线程，执行测试后销毁仍然存活的线程。
 *
 * @param[in] test 当前白盒测试描述符，由框架传入（本测试未直接使用）
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 * @param[in] test_hcpu 测试绑定的宿主 CPU 编号
 *
 * @return 测试通过返回 VMM_OK；线程创建、绑定或测试失败时返回相应错误码
 */
static int mutex8_run(struct white_box_test *test, vmm_char_device_t *cdev, uint32_t test_hcpu)
{
    int     i, ret = VMM_OK;
    char    wname[VMM_FIELD_NAME_SIZE];
    uint8_t current_priority = vmm_scheduler_current_priority();

    /* Initialise global data */
    memset(workers, 0, sizeof(workers));

    /* Create worker threads */
    for (i = 0; i < NUM_THREADS; i++) {
        vmm_snprintf(wname, VMM_FIELD_NAME_SIZE, "mutex8_worker%d", i);
        workers[i] = vmm_threads_create(wname, mutex8_worker_thread_main, (void *)(uint64_t)i, current_priority, VMM_THREAD_DEF_TIME_SLICE);

        if (workers[i] == NULL) {
            ret = VMM_ERR_FAIL;
            goto destroy_workers;
        }
    }

    /* Do the test */
    ret = mutex8_do_test(cdev);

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

static struct white_box_test mutex8 = {
    .name = "mutex8",
    .run  = mutex8_run,
};

/**
 * @brief 注册 mutex8 测试
 *
 * @details 模块初始化时把测试描述符加入 "threads" 测试组，供 wboxtest 框架按组、按名或全部执行。
 *
 * @return wboxtest_register() 的返回值，VMM_OK 表示注册成功
 */
static int __init mutex8_init(void)
{
    return wboxtest_register("threads", &mutex8);
}

/**
 * @brief 注销 mutex8 测试
 *
 * @details 模块退出时从 "threads" 测试组移除测试描述符，并释放已空的测试组。
 */
static void __exit mutex8_exit(void)
{
    wboxtest_unregister(&mutex8);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
