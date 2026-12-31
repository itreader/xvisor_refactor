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
 * @file waitqueue1.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 等待队列 sleep/wakefirst/wakeall 测试（waitqueue1）
 *
 * This test verifies waitqueue sleep(), wakefirst(), wakeall() APIs
 * by creating four worker threads sleeping on separate waitqueues
 * and only wakeing up when requested.
 */

#include <libs/stringlib.h>
#include <libs/white_box_test.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_scheduler.h>
#include <vmm_stdio.h>
#include <vmm_threads.h>
#include <vmm_waitqueue.h>

#define MODULE_DESC      "waitqueue1 test"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (WBOXTEST_IPRIORITY + 1)
#define MODULE_INIT      waitqueue1_init
#define MODULE_EXIT      waitqueue1_exit

/* Number of threads */
#define NUM_THREADS      4

/* Sleep delay in milliseconds */
#define SLEEP_MSECS      (VMM_THREAD_DEF_TIME_SLICE / 1000000ULL)

/* Global data */
static vmm_thread_t *workers[NUM_THREADS];
static DECLARE_WAITQUEUE(wq0, NULL);
static DECLARE_WAITQUEUE(wq1, NULL);
static DECLARE_WAITQUEUE(wq2, NULL);
static DECLARE_WAITQUEUE(wq3, NULL);
static volatile int shared_data[NUM_THREADS];

/**
 * @brief 按线程编号返回对应的等待队列
 *
 * @details 通过 switch 把 0..3 映射到 wq0..wq3，供工作线程和测试主体取得同一等待队列对象。
 *
 * @param[in] thread_id 线程编号，取值 0..3
 *
 * @return 返回对应的等待队列指针；编号越界返回 NULL
 */
static vmm_wait_queue_t *waitqueue1_wq(int thread_id)
{
    switch (thread_id) {
        case 0:
            return &wq0;

        case 1:
            return &wq1;

        case 2:
            return &wq2;

        case 3:
            return &wq3;
        default:
            break;
    };

    return NULL;
}

/**
 * @brief waitqueue1 工作线程入口
 *
 * @details 根据线程编号选择 wq0..wq3 之一，循环在该等待队列上 sleep；每次被唤醒后把 shared_data[thread_id] 置 1。编号非法时直接结束。
 *
 * @param[in] data 线程创建时传入的参数，此处解释为线程编号
 *
 * @return 线程编号非法时返回 0；否则不返回
 */
static int waitqueue1_worker_thread_main(void *data)
{
    /* Pull out thread ID */
    int               thread_id  = (int)(uint64_t)data;
    vmm_wait_queue_t *wait_queue = waitqueue1_wq(thread_id);

    if (!wait_queue) {
        goto done;
    }

    while (1) {
        /* Sleep on waitqueue */
        vmm_waitqueue_sleep(wait_queue);

        /*
         * Set shared_data to signify that
         * we have woke-up.
         */
        shared_data[thread_id] = 1;
    }

done:
    return 0;
}

/**
 * @brief 执行 waitqueue1 测试主体
 *
 * @details 启动 4 个工作线程并等待其入睡；重复 10 轮，分别对每个等待队列调用 vmm_waitqueue_wakefirst() 与 vmm_waitqueue_wakeall()，每次唤醒后等待若干时间片并检查对应线程是否更新了共享标志。
 *
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 *
 * @return 未检测到失败时返回 VMM_OK，出现共享标志未更新时返回 VMM_ERR_FAIL
 *
 * @note wakefirst 与 wakeall 两处检查均固定读取 shared_data[0] 而不是 shared_data[w]：w>0 时无法验证对应队列的唤醒结果，且 w=0 的清零会干扰后续判断。属代码现状，本批仅登记不改。
 */
static int waitqueue1_do_test(vmm_char_device_t *cdev)
{
    int               i, w, failures = 0;
    vmm_wait_queue_t *wait_queue;

    /* Start workers */
    for (w = 0; w < NUM_THREADS; w++) {
        vmm_threads_start(workers[w]);
    }

    /* Wait for workers to sleep on waitqueue */
    vmm_msleep(SLEEP_MSECS * NUM_THREADS);

    /* Do this few times to stress waitqueue */
    for (i = 0; i < 10; i++) {
        /* Try wakefirst API */
        for (w = 0; w < NUM_THREADS; w++) {
            /* Get waitqueue pointer */
            wait_queue     = waitqueue1_wq(w);

            /* Reset shared_data to zero */
            shared_data[w] = 0;

            /* Wakeup worker using wakefirst */
            vmm_waitqueue_wakefirst(wait_queue);

            /* Wait for worker to update shared data */
            vmm_msleep(SLEEP_MSECS * NUM_THREADS);

            /* Check shared data for worker. It should be one. */
            if (shared_data[0] != 1) {
                vmm_cdev_printf(
                    cdev,
                    "error: i=%d w=%d wakefirst"
                    "shared data unmodified\n",
                    i, w);
                failures++;
            }
        }

        /* Try wakeall API */
        for (w = 0; w < NUM_THREADS; w++) {
            /* Get waitqueue pointer */
            wait_queue     = waitqueue1_wq(w);

            /* Reset shared_data to zero */
            shared_data[w] = 0;

            /* Wakeup worker using wakeall */
            vmm_waitqueue_wakeall(wait_queue);

            /* Wait for worker to update shared data */
            vmm_msleep(SLEEP_MSECS * NUM_THREADS);

            /* Check shared data for worker. It should be one. */
            if (shared_data[0] != 1) {
                vmm_cdev_printf(
                    cdev,
                    "error: i=%d w=%d wakeall"
                    "shared data unmodified\n",
                    i, w);
                failures++;
            }
        }
    }

    /*
     * We don't stop workers here instead we let them block and
     * destroyed later.
     */
    vmm_msleep(SLEEP_MSECS * NUM_THREADS);

    return (failures) ? VMM_ERR_FAIL : 0;
}

/**
 * @brief 创建并运行 waitqueue1 测试
 *
 * @details 以当前优先级创建 4 个工作线程，执行测试后统一销毁；工作线程在测试结束时保持阻塞并在此被回收。
 *
 * @param[in] test 当前白盒测试描述符，由框架传入（本测试未直接使用）
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 * @param[in] test_hcpu 测试绑定的宿主 CPU 编号
 *
 * @return 测试通过返回 VMM_OK；线程创建、绑定或测试失败时返回相应错误码
 */
static int waitqueue1_run(struct white_box_test *test, vmm_char_device_t *cdev, uint32_t test_hcpu)
{
    int     i, ret = VMM_OK;
    char    wname[VMM_FIELD_NAME_SIZE];
    uint8_t current_priority = vmm_scheduler_current_priority();

    /* Initialise global data */
    memset(workers, 0, sizeof(workers));

    /* Create worker threads */
    for (i = 0; i < NUM_THREADS; i++) {
        vmm_snprintf(wname, VMM_FIELD_NAME_SIZE, "waitqueue1_worker%d", i);
        workers[i] = vmm_threads_create(wname, waitqueue1_worker_thread_main, (void *)(uint64_t)i, current_priority, VMM_THREAD_DEF_TIME_SLICE);

        if (workers[i] == NULL) {
            ret = VMM_ERR_FAIL;
            goto destroy_workers;
        }
    }

    /* Do the test */
    ret = waitqueue1_do_test(cdev);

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

static struct white_box_test waitqueue1 = {
    .name = "waitqueue1",
    .run  = waitqueue1_run,
};

/**
 * @brief 注册 waitqueue1 测试
 *
 * @details 模块初始化时把测试描述符加入 "threads" 测试组，供 wboxtest 框架按组、按名或全部执行。
 *
 * @return wboxtest_register() 的返回值，VMM_OK 表示注册成功
 */
static int __init waitqueue1_init(void)
{
    return wboxtest_register("threads", &waitqueue1);
}

/**
 * @brief 注销 waitqueue1 测试
 *
 * @details 模块退出时从 "threads" 测试组移除测试描述符，并释放已空的测试组。
 */
static void __exit waitqueue1_exit(void)
{
    wboxtest_unregister(&waitqueue1);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
