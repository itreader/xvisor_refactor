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
 * @file waitqueue3.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 等待队列按优先级唤醒顺序测试（waitqueue3）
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

#define MODULE_DESC      "waitqueue3 test"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (WBOXTEST_IPRIORITY + 1)
#define MODULE_INIT      waitqueue3_init
#define MODULE_EXIT      waitqueue3_exit

/* Number of threads */
#define NUM_THREADS      4

/* Sleep delay in milliseconds */
#define SLEEP_MSECS      (VMM_THREAD_DEF_TIME_SLICE / 1000000ULL)

/* Global data */
static vmm_thread_t *workers[NUM_THREADS];
static DECLARE_WAITQUEUE(wq0, NULL);
static volatile int wake_count;
static volatile int wake_order[NUM_THREADS];

/**
 * @brief waitqueue3 工作线程入口
 *
 * @details 在共享等待队列 wq0 上循环睡眠；每次被唤醒后把本线程编号写入 wake_order[wake_count] 并递增 wake_count。所有线程同优先级，wakefirst 应按排队顺序唤醒。
 *
 * @param[in] data 线程创建时传入的参数，此处解释为线程编号
 *
 * @return 不可达，线程在无限循环中运行
 */
static int waitqueue3_worker_thread_main(void *data)
{
    /* Pull out thread ID */
    int thread_id = (int)(uint64_t)data;

    for (;;) {
        /* Sleep on waitqueue */
        vmm_waitqueue_sleep(&wq0);

        /* Update wakeup order */
        wake_order[wake_count++] = thread_id;
    }

    return 0;
}

/**
 * @brief 执行 waitqueue3 测试主体
 *
 * @details 逐个启动 4 个工作线程并等待其入睡；重复 10 轮，每轮先清零 wake_count 与 wake_order，再连续 4 次调用 vmm_waitqueue_wakefirst()，每次等待若干时间片，最后校验唤醒顺序必须为 0、1、2、3。
 *
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 *
 * @return 所有检查项通过返回 VMM_OK；存在失败项返回 VMM_ERR_FAIL
 */
static int waitqueue3_do_test(vmm_char_device_t *cdev)
{
    int i, w, failures = 0;

    /* Start workers */
    for (w = 0; w < NUM_THREADS; w++) {
        vmm_threads_start(workers[w]);

        /* Wait for worker to sleep on waitqueue */
        vmm_msleep(SLEEP_MSECS * NUM_THREADS);
    }

    /* Try this few times */
    for (i = 0; i < 10; i++) {
        /* Clear wakeup order */
        wake_count = 0;

        for (w = 0; w < NUM_THREADS; w++) {
            wake_order[w] = 0;
        }

        for (w = 0; w < NUM_THREADS; w++) {
            /* Wakeup worker using wakefirst */
            vmm_waitqueue_wakefirst(&wq0);

            /* Wait for worker to update wake order */
            vmm_msleep(SLEEP_MSECS * NUM_THREADS);
        }

        /* Check wakeup order */
        if ((wake_order[0] != 0) || (wake_order[1] != 1) || (wake_order[2] != 2) || (wake_order[3] != 3)) {
            vmm_cdev_printf(cdev, "error: wake order %d %d %d %d\n", wake_order[0], wake_order[1], wake_order[2], wake_order[3]);
            failures++;
        }
    }

    return (failures) ? VMM_ERR_FAIL : 0;
}

/**
 * @brief 创建并运行 waitqueue3 测试
 *
 * @details 以当前优先级创建 4 个工作线程，执行测试后销毁。
 *
 * @param[in] test 当前白盒测试描述符，由框架传入（本测试未直接使用）
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 * @param[in] test_hcpu 测试绑定的宿主 CPU 编号
 *
 * @return 测试通过返回 VMM_OK；线程创建、绑定或测试失败时返回相应错误码
 */
static int waitqueue3_run(struct white_box_test *test, vmm_char_device_t *cdev, uint32_t test_hcpu)
{
    int     i, ret = VMM_OK;
    char    wname[VMM_FIELD_NAME_SIZE];
    uint8_t current_priority = vmm_scheduler_current_priority();

    /* Initialise global data */
    memset(workers, 0, sizeof(workers));

    /* Create worker threads */
    for (i = 0; i < NUM_THREADS; i++) {
        vmm_snprintf(wname, VMM_FIELD_NAME_SIZE, "waitqueue3_worker%d", i);
        workers[i] = vmm_threads_create(wname, waitqueue3_worker_thread_main, (void *)(uint64_t)i, current_priority, VMM_THREAD_DEF_TIME_SLICE);

        if (workers[i] == NULL) {
            ret = VMM_ERR_FAIL;
            goto destroy_workers;
        }
    }

    /* Do the test */
    ret = waitqueue3_do_test(cdev);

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

static struct white_box_test waitqueue3 = {
    .name = "waitqueue3",
    .run  = waitqueue3_run,
};

/**
 * @brief 注册 waitqueue3 测试
 *
 * @details 模块初始化时把测试描述符加入 "threads" 测试组，供 wboxtest 框架按组、按名或全部执行。
 *
 * @return wboxtest_register() 的返回值，VMM_OK 表示注册成功
 */
static int __init waitqueue3_init(void)
{
    return wboxtest_register("threads", &waitqueue3);
}

/**
 * @brief 注销 waitqueue3 测试
 *
 * @details 模块退出时从 "threads" 测试组移除测试描述符，并释放已空的测试组。
 */
static void __exit waitqueue3_exit(void)
{
    wboxtest_unregister(&waitqueue3);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
