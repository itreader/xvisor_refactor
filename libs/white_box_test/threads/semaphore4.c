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
 * @file semaphore4.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 信号量非持有者释放测试（semaphore4）
 *
 * This test exercises the fact that semaphore acquired by one thread
 * can be released by another thread because semaphore does not honour
 * ownership like mutex does.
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

#define MODULE_DESC      "semaphore4 test"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (WBOXTEST_IPRIORITY + 1)
#define MODULE_INIT      semaphore4_init
#define MODULE_EXIT      semaphore4_exit

/* Number of threads */
#define NUM_THREADS      1

/* Sleep delay in milliseconds */
#define SLEEP_MSECS      (VMM_THREAD_DEF_TIME_SLICE / 1000000ULL)

/* Global data */
static vmm_thread_t *workers[NUM_THREADS];
static DEFINE_SEMAPHORE(s1, 3, 3);
static int shared_data[NUM_THREADS];

/**
 * @brief semaphore4 工作线程入口
 *
 * @details 对 s1 连续 down 三次后置位 shared_data[thread_id] 并无限 msleep，用于验证信号量不检查释放者身份。
 *
 * @param[in] data 线程创建时传入的参数，此处解释为线程编号
 *
 * @return down 失败时返回错误码；成功后不返回
 */
static int semaphore4_worker_thread_main(void *data)
{
    int rc;
    int i, thread_id = (int)(uint64_t)data;

    for (i = 0; i < 3; i++) {
        rc = vmm_semaphore_down(&s1);

        if (rc) {
            return rc;
        }
    }

    shared_data[thread_id] = 1;

    for (;;) {
        vmm_msleep(SLEEP_MSECS);
    }

    return 0;
}

/**
 * @brief 执行 semaphore4 测试主体
 *
 * @details 启动 worker0 占满 s1 的 3 个计数，确认共享标志已置位且可用计数为 0；随后由主线程（并非持有者）连续 up 三次，要求每次都成功并把计数恢复到 3，证明信号量允许跨线程释放。
 *
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 *
 * @return 所有检查项通过返回 VMM_OK；存在失败项返回 VMM_ERR_FAIL
 */
static int semaphore4_do_test(vmm_char_device_t *cdev)
{
    int i, rc, failures = 0;

    /* Clear shared data */
    for (i = 0; i < NUM_THREADS; i++) {
        shared_data[i] = 0;
    }

    /* s1 semaphore should be available */
    if (vmm_semaphore_avail(&s1) != 3) {
        vmm_cdev_printf(cdev, "error: initial semaphore not available\n");
        failures++;
    }

    /* Start worker0 */
    vmm_threads_start(workers[0]);

    /* Wait for worker0 to acquire s1 semaphore */
    vmm_msleep(SLEEP_MSECS * 10);

    /* Check worker0 shared data */
    if (shared_data[0] != 1) {
        vmm_cdev_printf(cdev, "error: worker0 shared data not updated\n");
        failures++;
    }

    /* s1 semaphore should not be available */
    if (vmm_semaphore_avail(&s1) != 0) {
        vmm_cdev_printf(cdev, "error: semaphore available\n");
        failures++;
    }

    /* Release s1 acquired by worker0 */
    for (i = 0; i < 3; i++) {
        rc = vmm_semaphore_up(&s1);

        if (rc) {
            vmm_cdev_printf(cdev, "error: semaphore not released\n");
            failures++;
        }
    }

    /* s1 semaphore should be available */
    if (vmm_semaphore_avail(&s1) != 3) {
        vmm_cdev_printf(cdev, "error: semaphore not available\n");
        failures++;
    }

    return (failures) ? VMM_ERR_FAIL : 0;
}

/**
 * @brief 创建并运行 semaphore4 测试
 *
 * @details 以当前优先级创建 1 个工作线程并绑定到 test_hcpu，执行测试后销毁。
 *
 * @param[in] test 当前白盒测试描述符，由框架传入（本测试未直接使用）
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 * @param[in] test_hcpu 测试绑定的宿主 CPU 编号
 *
 * @return 测试通过返回 VMM_OK；线程创建、绑定或测试失败时返回相应错误码
 */
static int semaphore4_run(struct white_box_test *test, vmm_char_device_t *cdev, uint32_t test_hcpu)
{
    int                  i, ret = VMM_OK;
    char                 wname[VMM_FIELD_NAME_SIZE];
    uint8_t              current_priority = vmm_scheduler_current_priority();
    const vmm_cpumask_t *cpu_mask         = vmm_cpumask_of(test_hcpu);

    /* Initialise global data */
    memset(workers, 0, sizeof(workers));

    /* Create worker threads */
    for (i = 0; i < NUM_THREADS; i++) {
        vmm_snprintf(wname, VMM_FIELD_NAME_SIZE, "semaphore4_worker%d", i);
        workers[i] = vmm_threads_create(wname, semaphore4_worker_thread_main, (void *)(uint64_t)i, current_priority, VMM_THREAD_DEF_TIME_SLICE);

        if (workers[i] == NULL) {
            ret = VMM_ERR_FAIL;
            goto destroy_workers;
        }

        vmm_threads_set_affinity(workers[i], cpu_mask);
    }

    /* Do the test */
    ret = semaphore4_do_test(cdev);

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

static struct white_box_test semaphore4 = {
    .name = "semaphore4",
    .run  = semaphore4_run,
};

/**
 * @brief 注册 semaphore4 测试
 *
 * @details 模块初始化时把测试描述符加入 "threads" 测试组，供 wboxtest 框架按组、按名或全部执行。
 *
 * @return wboxtest_register() 的返回值，VMM_OK 表示注册成功
 */
static int __init semaphore4_init(void)
{
    return wboxtest_register("threads", &semaphore4);
}

/**
 * @brief 注销 semaphore4 测试
 *
 * @details 模块退出时从 "threads" 测试组移除测试描述符，并释放已空的测试组。
 */
static void __exit semaphore4_exit(void)
{
    wboxtest_unregister(&semaphore4);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
