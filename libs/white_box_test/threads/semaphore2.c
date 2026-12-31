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
 * @file semaphore2.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 线程销毁时自动归还信号量计数测试（semaphore2）
 *
 * This test exercises automatic release of semaphore. We do this by
 * creating three worker threads that will down s1 semaphore. The
 * main thread will destroy worker threads check if s1 semaphore is
 * automatically released.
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

#define MODULE_DESC      "semaphore2 test"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (WBOXTEST_IPRIORITY + 1)
#define MODULE_INIT      semaphore2_init
#define MODULE_EXIT      semaphore2_exit

/* Number of threads */
#define NUM_THREADS      3

/* Sleep delay in milliseconds */
#define SLEEP_MSECS      (VMM_THREAD_DEF_TIME_SLICE / 1000000ULL)

/* Global data */
static vmm_thread_t *workers[NUM_THREADS];
static DEFINE_SEMAPHORE(s1, 6, 6);

/**
 * @brief semaphore2 工作线程入口
 *
 * @details 对 s1 连续执行 thread_id+1 次 down，然后无限 msleep；线程被销毁时应自动归还其持有的全部信号量计数。
 *
 * @param[in] data 线程创建时传入的参数，此处解释为线程编号
 *
 * @return down 失败时返回错误码；成功后不返回
 */
static int semaphore2_worker_thread_main(void *data)
{
    int rc;
    int i, thread_id = (int)(uint64_t)data;

    for (i = 0; i <= thread_id; i++) {
        rc = vmm_semaphore_down(&s1);

        if (rc) {
            return rc;
        }
    }

    while (1) {
        vmm_msleep(SLEEP_MSECS);
    }

    return 0;
}

/**
 * @brief 执行 semaphore2 测试主体
 *
 * @details s1 初值与上限均为 6。依次启动 worker0/1/2（分别持有 1、2、3 个计数），每步检查剩余计数为 5、3、0；随后依次销毁 worker1、worker0、worker2，验证计数按 2、3、6 归还，证明每个线程持有的计数都被自动释放。
 *
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 *
 * @return 所有检查项通过返回 VMM_OK；存在失败项返回 VMM_ERR_FAIL
 */
static int semaphore2_do_test(vmm_char_device_t *cdev)
{
    int failures = 0;

    /* s1 semaphore should be available */
    if (vmm_semaphore_avail(&s1) != 6) {
        vmm_cdev_printf(cdev, "error: initial semaphore not available\n");
        failures++;
    }

    /* Start worker0 */
    vmm_threads_start(workers[0]);

    /* Wait for worker0 to acquire s1 semaphore */
    vmm_msleep(SLEEP_MSECS * 10);

    /* check s1 semaphore available count */
    if (vmm_semaphore_avail(&s1) != 5) {
        vmm_cdev_printf(cdev, "error: worker0 semaphore mismatch\n");
        failures++;
    }

    /* Start worker1 */
    vmm_threads_start(workers[1]);

    /* Wait for worker1 to acquire s1 semaphore */
    vmm_msleep(SLEEP_MSECS * 10);

    /* check s1 semaphore available count */
    if (vmm_semaphore_avail(&s1) != 3) {
        vmm_cdev_printf(cdev, "error: worker1 semaphore mismatch\n");
        failures++;
    }

    /* Start worker2 */
    vmm_threads_start(workers[2]);

    /* Wait for worker2 to acquire s1 semaphore */
    vmm_msleep(SLEEP_MSECS * 10);

    /* check s1 semaphore available count */
    if (vmm_semaphore_avail(&s1) != 0) {
        vmm_cdev_printf(cdev, "error: worker2 semaphore mismatch\n");
        failures++;
    }

    /* Destroy worker1 */
    vmm_threads_destroy(workers[1]);
    workers[1] = NULL;

    /* Wait for worker1 to be scheduled out */
    vmm_msleep(SLEEP_MSECS * 10);

    /* check s1 semaphore available count */
    if (vmm_semaphore_avail(&s1) != 2) {
        vmm_cdev_printf(cdev, "error: worker1 auto-release mismatch\n");
        failures++;
    }

    /* Destroy worker0 */
    vmm_threads_destroy(workers[0]);
    workers[0] = NULL;

    /* Wait for worker0 to be scheduled out */
    vmm_msleep(SLEEP_MSECS * 10);

    /* check s1 semaphore available count */
    if (vmm_semaphore_avail(&s1) != 3) {
        vmm_cdev_printf(cdev, "error: worker0 auto-release mismatch\n");
        failures++;
    }

    /* Destroy worker2 */
    vmm_threads_destroy(workers[2]);
    workers[2] = NULL;

    /* Wait for worker2 to be scheduled out */
    vmm_msleep(SLEEP_MSECS * 10);

    /* check s1 semaphore available count */
    if (vmm_semaphore_avail(&s1) != 6) {
        vmm_cdev_printf(cdev, "error: worker2 auto-release mismatch\n");
        failures++;
    }

    return (failures) ? VMM_ERR_FAIL : 0;
}

/**
 * @brief 创建并运行 semaphore2 测试
 *
 * @details 以当前优先级创建 3 个工作线程并绑定到 test_hcpu，执行测试后销毁剩余线程。
 *
 * @param[in] test 当前白盒测试描述符，由框架传入（本测试未直接使用）
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 * @param[in] test_hcpu 测试绑定的宿主 CPU 编号
 *
 * @return 测试通过返回 VMM_OK；线程创建、绑定或测试失败时返回相应错误码
 */
static int semaphore2_run(struct white_box_test *test, vmm_char_device_t *cdev, uint32_t test_hcpu)
{
    int                  i, ret = VMM_OK;
    char                 wname[VMM_FIELD_NAME_SIZE];
    uint8_t              current_priority = vmm_scheduler_current_priority();
    const vmm_cpumask_t *cpu_mask         = vmm_cpumask_of(test_hcpu);

    /* Initialise global data */
    memset(workers, 0, sizeof(workers));

    /* Create worker threads */
    for (i = 0; i < NUM_THREADS; i++) {
        vmm_snprintf(wname, VMM_FIELD_NAME_SIZE, "semaphore2_worker%d", i);
        workers[i] = vmm_threads_create(wname, semaphore2_worker_thread_main, (void *)(uint64_t)i, current_priority, VMM_THREAD_DEF_TIME_SLICE);

        if (workers[i] == NULL) {
            ret = VMM_ERR_FAIL;
            goto destroy_workers;
        }

        vmm_threads_set_affinity(workers[i], cpu_mask);
    }

    /* Do the test */
    ret = semaphore2_do_test(cdev);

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

static struct white_box_test semaphore2 = {
    .name = "semaphore2",
    .run  = semaphore2_run,
};

/**
 * @brief 注册 semaphore2 测试
 *
 * @details 模块初始化时把测试描述符加入 "threads" 测试组，供 wboxtest 框架按组、按名或全部执行。
 *
 * @return wboxtest_register() 的返回值，VMM_OK 表示注册成功
 */
static int __init semaphore2_init(void)
{
    return wboxtest_register("threads", &semaphore2);
}

/**
 * @brief 注销 semaphore2 测试
 *
 * @details 模块退出时从 "threads" 测试组移除测试描述符，并释放已空的测试组。
 */
static void __exit semaphore2_exit(void)
{
    wboxtest_unregister(&semaphore2);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
