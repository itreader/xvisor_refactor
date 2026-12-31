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
 * @file kern4.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 内核线程 sleep/wakeup 接口测试（kern4）
 *
 * This test verifies vmm_threads_sleep() and vmm_threads_wakeup() APIs
 * by creating four worker threads which sleep using sleep() API and only
 * wakeing up when requested using wakeup() API.
 */

#include <libs/stringlib.h>
#include <libs/white_box_test.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_scheduler.h>
#include <vmm_stdio.h>
#include <vmm_threads.h>

#define MODULE_DESC      "kern4 test"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (WBOXTEST_IPRIORITY + 1)
#define MODULE_INIT      kern4_init
#define MODULE_EXIT      kern4_exit

/* Number of threads */
#define NUM_THREADS      4

/* Sleep delay in milliseconds */
#define SLEEP_MSECS      (VMM_THREAD_DEF_TIME_SLICE / 1000000ULL)

/* Global data */
static vmm_thread_t *workers[NUM_THREADS];
static volatile int  shared_data[NUM_THREADS];

/**
 * @brief kern4 工作线程入口
 *
 * @details 调用 vmm_threads_sleep() 主动睡眠，被 vmm_threads_wakeup() 唤醒后把 shared_data[thread_id] 置 1，然后再次进入睡眠，循环往复。
 *
 * @param[in] data 线程创建时传入的参数，此处解释为线程编号
 *
 * @return 不可达，线程在无限循环中运行
 */
static int kern4_worker_thread_main(void *data)
{
    /* Pull out thread ID */
    int thread_id = (int)(uint64_t)data;

    for (;;) {
        /* Sleep using vmm_threads API */
        vmm_threads_sleep(workers[thread_id]);

        /*
         * Set shared_data to signify that
         * we have woke-up.
         */
        shared_data[thread_id] = 1;
    }

    return 0;
}

/**
 * @brief 执行 kern4 测试主体
 *
 * @details 启动 4 个同优先级工作线程并等待其进入睡眠；重复 10 轮，对每个线程先清零 shared_data[w]、调用 vmm_threads_wakeup() 唤醒，等待若干时间片后检查该线程是否已置位共享标志。
 *
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 *
 * @return 未检测到失败时返回 VMM_OK，出现共享标志未更新时返回 VMM_ERR_FAIL
 *
 * @note 检查语句固定读取 shared_data[0] 而不是 shared_data[w]：w>0 时无法验证对应线程是否被唤醒，且每次 w=0 的清零会掩盖其他线程的写入。属代码现状，本批仅登记不改。
 */
static int kern4_do_test(vmm_char_device_t *cdev)
{
    int i, w, failures = 0;

    /* Start workers */
    for (w = 0; w < NUM_THREADS; w++) {
        vmm_threads_start(workers[w]);
    }

    /* Wait for workers to sleep */
    vmm_msleep(SLEEP_MSECS * NUM_THREADS);

    /* Do this few times */
    for (i = 0; i < 10; i++) {
        /* Try wakeup API */
        for (w = 0; w < NUM_THREADS; w++) {
            /* Reset shared_data to zero */
            shared_data[w] = 0;

            /* Wakeup worker using wakefirst */
            vmm_threads_wakeup(workers[w]);

            /* Wait for worker to update shared data */
            vmm_msleep(SLEEP_MSECS * NUM_THREADS);

            /* Check shared data for worker. It should be one. */
            if (shared_data[0] != 1) {
                vmm_cdev_printf(
                    cdev,
                    "error: i=%d w=%d wakeup"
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
 * @brief 创建并运行 kern4 测试
 *
 * @details 创建 4 个与当前线程同优先级的工作线程，执行测试后统一销毁；工作线程在测试结束时保持阻塞状态，由销毁流程回收。
 *
 * @param[in] test 当前白盒测试描述符，由框架传入（本测试未直接使用）
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 * @param[in] test_hcpu 测试绑定的宿主 CPU 编号
 *
 * @return 测试通过返回 VMM_OK；线程创建、绑定或测试失败时返回相应错误码
 */
static int kern4_run(struct white_box_test *test, vmm_char_device_t *cdev, uint32_t test_hcpu)
{
    int     i, ret = VMM_OK;
    char    wname[VMM_FIELD_NAME_SIZE];
    uint8_t current_priority = vmm_scheduler_current_priority();

    /* Initialise global data */
    memset(workers, 0, sizeof(workers));

    /* Create worker threads */
    for (i = 0; i < NUM_THREADS; i++) {
        vmm_snprintf(wname, VMM_FIELD_NAME_SIZE, "kern4_worker%d", i);
        workers[i] = vmm_threads_create(wname, kern4_worker_thread_main, (void *)(uint64_t)i, current_priority, VMM_THREAD_DEF_TIME_SLICE);

        if (workers[i] == NULL) {
            ret = VMM_ERR_FAIL;
            goto destroy_workers;
        }
    }

    /* Do the test */
    ret = kern4_do_test(cdev);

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

static struct white_box_test kern4 = {
    .name = "kern4",
    .run  = kern4_run,
};

/**
 * @brief 注册 kern4 测试
 *
 * @details 模块初始化时把测试描述符加入 "threads" 测试组，供 wboxtest 框架按组、按名或全部执行。
 *
 * @return wboxtest_register() 的返回值，VMM_OK 表示注册成功
 */
static int __init kern4_init(void)
{
    return wboxtest_register("threads", &kern4);
}

/**
 * @brief 注销 kern4 测试
 *
 * @details 模块退出时从 "threads" 测试组移除测试描述符，并释放已空的测试组。
 */
static void __exit kern4_exit(void)
{
    wboxtest_unregister(&kern4);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
