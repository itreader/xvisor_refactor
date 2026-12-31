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
 * @file semaphore1.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 信号量阻塞与唤醒测试（semaphore1）
 *
 * This test exercises blocking on a semaphore. We do this by creating
 * a worker thread that will down s1 semaphore and up s2 semaphore. The
 * worker will block on s1 and when woken-up will up s2.
 */

#include <libs/stringlib.h>
#include <libs/white_box_test.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_scheduler.h>
#include <vmm_semaphore.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_threads.h>

#define MODULE_DESC      "semaphore1 test"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (WBOXTEST_IPRIORITY + 1)
#define MODULE_INIT      semaphore1_init
#define MODULE_EXIT      semaphore1_exit

/* Number of threads */
#define NUM_THREADS      1

/* Sleep delay in milliseconds */
#define SLEEP_MSECS      (VMM_THREAD_DEF_TIME_SLICE / 1000000ULL)

/* Global data */
static vmm_thread_t *workers[NUM_THREADS];
static DEFINE_SEMAPHORE(s1, 1, 1);
static DEFINE_SEMAPHORE(s2, 1, 0);

/**
 * @brief semaphore1 工作线程入口
 *
 * @details 先 down 信号量 s1，成功后再 up 信号量 s2，随后无限 msleep。主线程先占用 s1，因此 worker 会阻塞在 s1 上，直到主线程释放才继续。
 *
 * @param[in] data 线程创建时传入的参数，此处解释为线程编号
 *
 * @return down/up 失败时返回错误码；成功完成两个操作后不再返回
 */
static int semaphore1_worker_thread_main(void *data)
{
    int rc;

    rc = vmm_semaphore_down(&s1);

    if (rc) {
        return rc;
    }

    rc = vmm_semaphore_up(&s2);

    if (rc) {
        return rc;
    }

    while (1) {
        vmm_msleep(SLEEP_MSECS);
    }

    return 0;
}

/**
 * @brief 执行 semaphore1 测试主体
 *
 * @details 初始化 s1（初值 1、上限 1）与 s2（初值 0、上限 1），检查 s1 可用、s2 不可用；主线程占用 s1 后启动 worker，确认 s2 仍不可用；释放 s1 后等待 worker 被唤醒并 up s2，最后确认 s2 变为可用。
 *
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 *
 * @return 所有检查项通过返回 VMM_OK；存在失败项返回 VMM_ERR_FAIL
 */
static int semaphore1_do_test(vmm_char_device_t *cdev)
{
    int rc, failures = 0;

    /* Initialize semaphores */
    INIT_SEMAPHORE(&s1, 1, 1);
    INIT_SEMAPHORE(&s2, 1, 0);

    /* s1 semaphore should be available */
    if (!vmm_semaphore_avail(&s1)) {
        failures++;
    }

    /* s2 semaphore should not be available */
    if (vmm_semaphore_avail(&s2)) {
        failures++;
    }

    /* Acquire s1 semaphore */
    rc = vmm_semaphore_down(&s1);

    if (rc) {
        return rc;
    }

    /* Start workers */
    vmm_threads_start(workers[0]);

    /* Wait for worker0 block on s1 semaphore */
    vmm_msleep(SLEEP_MSECS * 10);

    /* s2 semaphore should not be available */
    if (vmm_semaphore_avail(&s2)) {
        failures++;
    }

    /* Release s1 semaphore */
    rc = vmm_semaphore_up(&s1);

    if (rc) {
        return rc;
    }

    /* Wait for worker0 wakeup and release s2 semaphore */
    vmm_msleep(SLEEP_MSECS * 10);

    /* s2 semaphore should be available */
    if (!vmm_semaphore_avail(&s2)) {
        failures++;
    }

    /* Stop workers */
    vmm_threads_stop(workers[0]);

    return (failures) ? VMM_ERR_FAIL : 0;
}

/**
 * @brief 创建并运行 semaphore1 测试
 *
 * @details 以当前优先级创建 1 个工作线程并绑定到 test_hcpu，执行测试后销毁。
 *
 * @param[in] test 当前白盒测试描述符，由框架传入（本测试未直接使用）
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 * @param[in] test_hcpu 测试绑定的宿主 CPU 编号
 *
 * @return 测试通过返回 VMM_OK；线程创建、绑定或测试失败时返回相应错误码
 */
static int semaphore1_run(struct white_box_test *test, vmm_char_device_t *cdev, uint32_t test_hcpu)
{
    int                  i, ret = VMM_OK;
    char                 wname[VMM_FIELD_NAME_SIZE];
    uint8_t              current_priority = vmm_scheduler_current_priority();
    const vmm_cpumask_t *cpu_mask         = vmm_cpumask_of(test_hcpu);

    /* Initialise global data */
    memset(workers, 0, sizeof(workers));

    /* Create worker threads */
    for (i = 0; i < NUM_THREADS; i++) {
        vmm_snprintf(wname, VMM_FIELD_NAME_SIZE, "semaphore1_worker%d", i);
        workers[i] = vmm_threads_create(wname, semaphore1_worker_thread_main, (void *)(uint64_t)i, current_priority, VMM_THREAD_DEF_TIME_SLICE);

        if (workers[i] == NULL) {
            ret = VMM_ERR_FAIL;
            goto destroy_workers;
        }

        vmm_threads_set_affinity(workers[i], cpu_mask);
    }

    /* Do the test */
    ret = semaphore1_do_test(cdev);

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

static struct white_box_test semaphore1 = {
    .name = "semaphore1",
    .run  = semaphore1_run,
};

/**
 * @brief 注册 semaphore1 测试
 *
 * @details 模块初始化时把测试描述符加入 "threads" 测试组，供 wboxtest 框架按组、按名或全部执行。
 *
 * @return wboxtest_register() 的返回值，VMM_OK 表示注册成功
 */
static int __init semaphore1_init(void)
{
    return wboxtest_register("threads", &semaphore1);
}

/**
 * @brief 注销 semaphore1 测试
 *
 * @details 模块退出时从 "threads" 测试组移除测试描述符，并释放已空的测试组。
 */
static void __exit semaphore1_exit(void)
{
    wboxtest_unregister(&semaphore1);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
