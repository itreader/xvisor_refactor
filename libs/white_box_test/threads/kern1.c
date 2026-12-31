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
 * @file kern1.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 内核线程 API 非法参数处理测试（kern1）
 *
 * 本测试校验内核 API 对非法参数的处理。除初始化阶段外，应用代码可能
 * 调用且需要参数检查的 API 只有线程创建接口。
 *
 * 本文件主要改编自 Atomthreads 源码中的 tests/kern1.c。
 *
 * 更多信息请访问：http://atomthreads.com
 */

#include <libs/stringlib.h>
#include <libs/white_box_test.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_scheduler.h>
#include <vmm_stdio.h>
#include <vmm_threads.h>

#define MODULE_DESC      "kern1 test"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (WBOXTEST_IPRIORITY + 1)
#define MODULE_INIT      kern1_init
#define MODULE_EXIT      kern1_exit

/**
 * @brief 空线程入口，仅作为合法回调地址使用
 *
 * @details 该线程不会被调度执行，因此函数体不做任何工作。
 *
 * @param[in] data 线程私有数据，本函数未使用
 *
 * @return 恒返回 0
 */

static int dummy_thread_main(void *data)
{
    /* Nothing to do here. */
    return 0;
}

/**
 * @brief 校验线程创建接口对非法参数的拒绝行为
 *
 * @details 依次以空名称、空入口函数、越界优先级调用 vmm_threads_create()，
 *          期望三次调用均返回 NULL；最后以合法参数创建线程并销毁，
 *          确认正常路径仍然可用。
 *
 * @param[in] test 当前白盒测试描述，本函数未使用
 * @param[in] cdev 测试输出使用的字符设备，本函数未使用
 * @param[in] test_hcpu 测试宿主 CPU 编号，本函数未使用
 *
 * @return VMM_OK 表示全部参数校验符合预期；VMM_ERR_FAIL 表示出现
 *         预期之外的创建结果
 */

static int kern1_run(struct white_box_test *test, vmm_char_device_t *cdev, uint32_t test_hcpu)
{
    vmm_thread_t *ti;

    ti = vmm_threads_create(NULL, dummy_thread_main, NULL, VMM_THREAD_DEF_PRIORITY, VMM_THREAD_DEF_TIME_SLICE);

    if (ti != NULL) {
        return VMM_ERR_FAIL;
    }

    ti = vmm_threads_create("dummy", NULL, NULL, VMM_THREAD_DEF_PRIORITY, VMM_THREAD_DEF_TIME_SLICE);

    if (ti != NULL) {
        return VMM_ERR_FAIL;
    }

    ti = vmm_threads_create("dummy", dummy_thread_main, NULL, VMM_VCPU_MAX_PRIORITY + 1, VMM_THREAD_DEF_TIME_SLICE);

    if (ti != NULL) {
        return VMM_ERR_FAIL;
    }

    ti = vmm_threads_create("dummy", dummy_thread_main, NULL, VMM_THREAD_DEF_PRIORITY, VMM_THREAD_DEF_TIME_SLICE);

    if (ti == NULL) {
        return VMM_ERR_FAIL;
    }

    vmm_threads_destroy(ti);

    return 0;
}

static struct white_box_test kern1 = {
    .name = "kern1",
    .run  = kern1_run,
};

/**
 * @brief 注册 kern1 测试用例
 *
 * @return wboxtest_register() 的返回值，VMM_OK 表示注册成功
 */

static int __init kern1_init(void)
{
    return wboxtest_register("threads", &kern1);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit kern1_exit(void)
{
    wboxtest_unregister(&kern1);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
