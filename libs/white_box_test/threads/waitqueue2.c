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
 * @file waitqueue2.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 等待队列带超时睡眠测试（waitqueue2）
 *
 * 本测试验证等待队列的带超时睡眠接口：在没有任何唤醒者的情况下，
 * 线程以递增的超时时间睡眠，检查每次都返回超时错误，且实际耗时
 * 不少于请求值。
 *
 * This source has been largely adapted from Atomthreads Sources:
 * <atomthreads_source>/tests/waitqueue2.c
 *
 * For more info visit: http://atomthreads.com
 */

#include <libs/stringlib.h>
#include <libs/white_box_test.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_scheduler.h>
#include <vmm_stdio.h>
#include <vmm_threads.h>
#include <vmm_timer.h>
#include <vmm_waitqueue.h>

#define MODULE_DESC      "waitqueue2 test"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (WBOXTEST_IPRIORITY + 1)
#define MODULE_INIT      waitqueue2_init
#define MODULE_EXIT      waitqueue2_exit

/* Sleep delay in milliseconds */
#define SLEEP_MSECS      (VMM_THREAD_DEF_TIME_SLICE / 1000000ULL)

/* Global data */
static DECLARE_WAITQUEUE(wq0, NULL);

/**
 * @brief 验证等待队列睡眠超时及计时精度
 *
 * @details 使用静态声明的 wq0，循环 10 次以 i 倍 SLEEP_MSECS 为超时调用 vmm_waitqueue_sleep_timeout()。由于没有任何唤醒者，要求每次都返回 VMM_ERR_TIMEDOUT，并且实际经过的时间不少于请求的超时值；否则打印错误并累加 failures。
 *
 * @param[in] cdev 用于输出错误信息的字符设备
 *
 * @return 全部检查通过返回 VMM_OK；出现未超时或提前返回时返回 VMM_ERR_FAIL
 */
static int waitqueue2_do_test(vmm_char_device_t *cdev)
{
    uint64_t i, timeout, etimeout, tstamp;
    int      rc, failures = 0;

    /* Try waitqueue with timeout few times */
    for (i = 1; i <= 10; i++) {
        /* Save current timestamp */
        tstamp   = vmm_timer_timestamp();

        /* Lock mutex with timeout */
        etimeout = i * SLEEP_MSECS * 1000000ULL;
        timeout  = etimeout;
        rc       = vmm_waitqueue_sleep_timeout(&wq0, &timeout);

        if (rc != VMM_ERR_TIMEDOUT) {
            vmm_cdev_printf(cdev, "error: did not timeout\n");
            failures++;
        }

        /* Check elapsed time */
        tstamp = vmm_timer_timestamp() - tstamp;

        if (tstamp < etimeout) {
            vmm_cdev_printf(cdev, "error: time elapsed %" PRIu64 " nanosecs instead of %" PRIu64 " nanosecs", tstamp, etimeout);
            failures++;
        }
    }

    return (failures) ? VMM_ERR_FAIL : 0;
}

/**
 * @brief 运行等待队列超时测试
 *
 * @details 直接调用 waitqueue2_do_test()，不使用 test 与 test_hcpu 参数。
 *
 * @param[in] test 当前白盒测试描述符（未直接使用）
 * @param[in] cdev 用于输出错误信息的字符设备
 * @param[in] test_hcpu 测试绑定的宿主 CPU 编号（未直接使用）
 *
 * @return 返回 waitqueue2_do_test() 的测试结果
 */
static int waitqueue2_run(struct white_box_test *test, vmm_char_device_t *cdev, uint32_t test_hcpu)
{
    /* Do the test */
    return waitqueue2_do_test(cdev);
}

static struct white_box_test waitqueue2 = {
    .name = "waitqueue2",
    .run  = waitqueue2_run,
};

/**
 * @brief 注册 waitqueue2 测试
 *
 * @details 模块初始化时把测试描述符加入 "threads" 测试组，供 wboxtest 框架按组、按名或全部执行。
 *
 * @return wboxtest_register() 的返回值，VMM_OK 表示注册成功
 */
static int __init waitqueue2_init(void)
{
    return wboxtest_register("threads", &waitqueue2);
}

/**
 * @brief 注销 waitqueue2 测试
 *
 * @details 模块退出时从 "threads" 测试组移除测试描述符，并释放已空的测试组。
 */
static void __exit waitqueue2_exit(void)
{
    wboxtest_unregister(&waitqueue2);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
