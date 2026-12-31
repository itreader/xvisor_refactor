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
 * @file mutex3.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 多线程按优先级排队获取互斥量测试（mutex3）
 *
 * With multiple threads blocking on a single mutex, this test confirms
 * that they are woken in order based on their priority  when the mutex
 * is released. The correct order for waking is that the higher priority
 * threads are woken first, followed by the lower priority threads.
 *
 * To test this we create four threads with different priority which all
 * wait on a single mutex:
 *
 * Thread 0: x priority
 * Thread 1: x-1 priority
 * Thread 2: x-2 priority
 * Thread 3: x-3 priority
 *
 * The threads are forced to start blocking on the same mutex.
 *
 * We expect to see them woken up in the following order:
 *  0, 1, 2, 3
 *
 * This proves the multiple blocking thread ordering in terms of the
 * priority-queueing.
 *
 * This source has been largely adapted from Atomthreads Sources:
 * <atomthreads_source>/tests/mutex3.c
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

#define MODULE_DESC      "mutex3 test"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (WBOXTEST_IPRIORITY + 1)
#define MODULE_INIT      mutex3_init
#define MODULE_EXIT      mutex3_exit

/* Number of threads */
#define NUM_THREADS      4

/* Sleep delay in milliseconds */
#define SLEEP_MSECS      (VMM_THREAD_DEF_TIME_SLICE / 1000000ULL)

/* Global data */
static vmm_thread_t *workers[NUM_THREADS];
static DEFINE_MUTEX(wake_mutex);
static volatile int wake_count;
static volatile int wake_order[NUM_THREADS];

/**
 * @brief mutex3 工作线程入口
 *
 * @details 获取 wake_mutex 后，把本线程编号写入 wake_order[wake_count] 并递增 wake_count，然后释放锁。由于主线程先持有 wake_mutex，四个线程会按优先级顺序排队。
 *
 * @param[in] data 线程创建时传入的参数，此处解释为线程编号
 *
 * @return 正常返回 0
 */
static int mutex3_worker_thread_main(void *data)
{
    /* Pull out thread ID */
    int thread_id = (int)(uint64_t)data;

    /* Acquire wake mutex */
    vmm_mutex_lock(&wake_mutex);

    /*
     * Store our thread ID in the array using the current
     * wake_count order. The threads are holding ownership
     * of a mutex here, which provides protection for this
     * global data.
     */
    wake_order[wake_count++] = thread_id;

    /* Release wake mutex */
    vmm_mutex_unlock(&wake_mutex);

    return 0;
}

/**
 * @brief 执行 mutex3 测试主体
 *
 * @details 主线程先获取 wake_mutex，再启动 4 个优先级依次降低的工作线程，使其全部阻塞在该互斥量上；释放后各线程按优先级依次获得锁并记录编号，最后校验唤醒顺序必须为 0、1、2、3。
 *
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 *
 * @return 所有检查项通过返回 VMM_OK；存在失败项返回 VMM_ERR_FAIL
 */
static int mutex3_do_test(vmm_char_device_t *cdev)
{
    int failures = 0;

    /* Acquire wake mutex */
    vmm_mutex_lock(&wake_mutex);

    /* Initialize wake order and wake count */
    wake_count    = 0;
    wake_order[0] = 0;
    wake_order[1] = 0;
    wake_order[2] = 0;
    wake_order[3] = 0;

    /* Start workers */
    vmm_threads_start(workers[0]);
    vmm_threads_start(workers[1]);
    vmm_threads_start(workers[2]);
    vmm_threads_start(workers[3]);
    vmm_msleep(SLEEP_MSECS * 40);

    /* Release wake mutex */
    vmm_mutex_unlock(&wake_mutex);
    vmm_msleep(SLEEP_MSECS * 40);

    /* Check wakeup order */
    if ((wake_order[0] != 0) || (wake_order[1] != 1) || (wake_order[2] != 2) || (wake_order[3] != 3)) {
        failures++;
    }

    /* Stop workers */
    vmm_threads_stop(workers[3]);
    vmm_threads_stop(workers[2]);
    vmm_threads_stop(workers[1]);
    vmm_threads_stop(workers[0]);

    return (failures) ? VMM_ERR_FAIL : 0;
}

/**
 * @brief 创建并运行 mutex3 测试
 *
 * @details 先检查当前优先级是否足以创建 4 个逐级降低优先级的线程，然后创建线程并绑定到 test_hcpu，执行测试后销毁。
 *
 * @param[in] test 当前白盒测试描述符，由框架传入（本测试未直接使用）
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 * @param[in] test_hcpu 测试绑定的宿主 CPU 编号
 *
 * @return 优先级不足返回 VMM_ERR_INVALID；创建线程失败或测试失败时返回相应错误码
 */
static int mutex3_run(struct white_box_test *test, vmm_char_device_t *cdev, uint32_t test_hcpu)
{
    int                  i, ret = VMM_OK;
    char                 wname[VMM_FIELD_NAME_SIZE];
    uint8_t              current_priority = vmm_scheduler_current_priority();
    const vmm_cpumask_t *cpu_mask         = vmm_cpumask_of(test_hcpu);

    /* Ensure we have sufficiently higher priority */
    if ((current_priority - VMM_THREAD_MIN_PRIORITY + 1) < NUM_THREADS) {
        vmm_cdev_printf(
            cdev,
            "Current priority %d non-sufficient to "
            "create %d threads of lower priority\n",
            (uint32_t)current_priority, NUM_THREADS);
        return VMM_ERR_INVALID;
    }

    /* Initialise global data */
    memset(workers, 0, sizeof(workers));

    /* Create worker threads */
    for (i = 0; i < NUM_THREADS; i++) {
        vmm_snprintf(wname, VMM_FIELD_NAME_SIZE, "mutex3_worker%d", i);
        workers[i] = vmm_threads_create(wname, mutex3_worker_thread_main, (void *)(uint64_t)i, current_priority - i, VMM_THREAD_DEF_TIME_SLICE);

        if (workers[i] == NULL) {
            ret = VMM_ERR_FAIL;
            goto destroy_workers;
        }

        vmm_threads_set_affinity(workers[i], cpu_mask);
    }

    /* Do the test */
    ret = mutex3_do_test(cdev);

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

static struct white_box_test mutex3 = {
    .name = "mutex3",
    .run  = mutex3_run,
};

/**
 * @brief 注册 mutex3 测试
 *
 * @details 模块初始化时把测试描述符加入 "threads" 测试组，供 wboxtest 框架按组、按名或全部执行。
 *
 * @return wboxtest_register() 的返回值，VMM_OK 表示注册成功
 */
static int __init mutex3_init(void)
{
    return wboxtest_register("threads", &mutex3);
}

/**
 * @brief 注销 mutex3 测试
 *
 * @details 模块退出时从 "threads" 测试组移除测试描述符，并释放已空的测试组。
 */
static void __exit mutex3_exit(void)
{
    wboxtest_unregister(&mutex3);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
