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
 * @file mutex4.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 互斥量加解锁压力测试（mutex4）
 *
 * Stress-tests mutex lock and unlock operations. Four threads are created
 * which are continually lock and unlock the same mutex, with no time delays
 * between each lock/unlock.
 *
 * This source has been largely adapted from Atomthreads Sources:
 * <atomthreads_source>/tests/mutex4.c
 *
 * For more info visit: http://atomthreads.com
 */

#include <libs/stringlib.h>
#include <libs/white_box_test.h>
#include <vmm_completion.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_mutex.h>
#include <vmm_scheduler.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_threads.h>

#define MODULE_DESC      "mutex4 test"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (WBOXTEST_IPRIORITY + 1)
#define MODULE_INIT      mutex4_init
#define MODULE_EXIT      mutex4_exit

/* Number of threads */
#define NUM_THREADS      4

/* Number of loops for stress-test */
#define NUM_LOOPS        10000

/* Sleep delay in milliseconds */
#define SLEEP_MSECS      (VMM_THREAD_DEF_TIME_SLICE / 1000000ULL)

/* Global data */
static vmm_thread_t *workers[NUM_THREADS];
static DEFINE_MUTEX(mutex1);
static vmm_completion_t work_done;

/**
 * @brief mutex4 工作线程入口
 *
 * @details 无延时地循环 NUM_LOOPS 次对 mutex1 加锁再解锁，全部完成后调用 vmm_completion_complete() 通知主线程。
 *
 * @param[in] data 线程创建时传入的参数，此处解释为线程编号
 *
 * @return 正常返回 0
 */
static int mutex4_worker_thread_main(void *data)
{
    int i;

    for (i = 0; i < NUM_LOOPS; i++) {
        /* Acquire wake mutex */
        vmm_mutex_lock(&mutex1);

        /* Release wake mutex */
        vmm_mutex_unlock(&mutex1);
    }

    /* Signal work done completion */
    vmm_completion_complete(&work_done);

    return 0;
}

/**
 * @brief 执行 mutex4 测试主体
 *
 * @details 初始化 work_done 完成量，主线程先持有 mutex1 再启动 4 个工作线程，随后释放锁让四个线程并发争抢；主线程按完成量等待 4 次完成通知后停止全部工作线程。
 *
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 *
 * @return 本函数恒返回 0，不反映任何失败
 *
 * @note 函数没有任何失败判定，始终返回 0，cdev 参数也未使用；除线程创建失败外，加解锁异常或完成量计数异常都不会被报告。属代码现状，本批仅登记不改。
 */
static int mutex4_do_test(vmm_char_device_t *cdev)
{
    int done_count = 0;

    /* Initialize work done completion */
    INIT_COMPLETION(&work_done);

    /* Acquire mutex1 */
    vmm_mutex_lock(&mutex1);

    /* Start workers */
    vmm_threads_start(workers[0]);
    vmm_threads_start(workers[1]);
    vmm_threads_start(workers[2]);
    vmm_threads_start(workers[3]);
    vmm_msleep(SLEEP_MSECS * 40);

    /* Release mutex1 */
    vmm_mutex_unlock(&mutex1);

    /* Wait for workers to complete */
    do {
        if (done_count == NUM_THREADS) {
            break;
        }

        vmm_completion_wait(&work_done);
        done_count++;
    } while (1);

    /* Stop workers */
    vmm_threads_stop(workers[3]);
    vmm_threads_stop(workers[2]);
    vmm_threads_stop(workers[1]);
    vmm_threads_stop(workers[0]);

    return 0;
}

/**
 * @brief 创建并运行 mutex4 测试
 *
 * @details 以当前优先级创建 4 个工作线程，执行压力测试后销毁。
 *
 * @param[in] test 当前白盒测试描述符，由框架传入（本测试未直接使用）
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 * @param[in] test_hcpu 测试绑定的宿主 CPU 编号
 *
 * @return 测试通过返回 VMM_OK；线程创建、绑定或测试失败时返回相应错误码
 */
static int mutex4_run(struct white_box_test *test, vmm_char_device_t *cdev, uint32_t test_hcpu)
{
    int     i, ret = VMM_OK;
    char    wname[VMM_FIELD_NAME_SIZE];
    uint8_t current_priority = vmm_scheduler_current_priority();

    /* Initialise global data */
    memset(workers, 0, sizeof(workers));

    /* Create worker threads */
    for (i = 0; i < NUM_THREADS; i++) {
        vmm_snprintf(wname, VMM_FIELD_NAME_SIZE, "mutex4_worker%d", i);
        workers[i] = vmm_threads_create(wname, mutex4_worker_thread_main, (void *)(uint64_t)i, current_priority, VMM_THREAD_DEF_TIME_SLICE);

        if (workers[i] == NULL) {
            ret = VMM_ERR_FAIL;
            goto destroy_workers;
        }
    }

    /* Do the test */
    ret = mutex4_do_test(cdev);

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

static struct white_box_test mutex4 = {
    .name = "mutex4",
    .run  = mutex4_run,
};

/**
 * @brief 注册 mutex4 测试
 *
 * @details 模块初始化时把测试描述符加入 "threads" 测试组，供 wboxtest 框架按组、按名或全部执行。
 *
 * @return wboxtest_register() 的返回值，VMM_OK 表示注册成功
 */
static int __init mutex4_init(void)
{
    return wboxtest_register("threads", &mutex4);
}

/**
 * @brief 注销 mutex4 测试
 *
 * @details 模块退出时从 "threads" 测试组移除测试描述符，并释放已空的测试组。
 */
static void __exit mutex4_exit(void)
{
    wboxtest_unregister(&mutex4);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
