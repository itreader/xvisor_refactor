/**
 * Copyright (c) 2015 Himanshu Chauhan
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
 * @file cmd_sleep.c
 * @author Himanshu Chauhan <hchauhan@xvisor-x86.org>
 * @brief sleep 命令的实现
 *
 * @details 向命令管理器（command manager）注册 `sleep` 命令，让执行命令的
 *          终端线程通过 vmm_ssleep()/vmm_msleep()/vmm_usleep() 挂起指定时长，
 *          并提供 `test_secs`/`test_msecs`/`test_usecs` 三种压测形式：多轮睡眠
 *          后用 vmm_timer_timestamp() 比较实测耗时与请求耗时，打印每轮偏差与
 *          平均偏差。
 */

#include <libs/mathlib.h>
#include <vmm_command_manager.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>
#include <vmm_version.h>

#define MODULE_DESC      "Command sleep"
#define MODULE_AUTHOR    "Himanshu Chauhan"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_sleep_init
#define MODULE_EXIT      cmd_sleep_exit

/**
 * @brief 向终端打印 `sleep` 命令的全部用法。
 *
 * @param[in] cdev 接收用法文本的虚拟字符设备（输出终端）
 */
static void cmd_sleep_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   sleep help\n");
    vmm_cdev_printf(cdev, "   sleep secs <number_of_seconds>\n");
    vmm_cdev_printf(cdev, "   sleep msecs <number_of_milliseconds>\n");
    vmm_cdev_printf(cdev, "   sleep usecs <number_of_microseconds>\n");
    vmm_cdev_printf(
        cdev, "   sleep test_secs <number_of_iterations> "
              "<seconds_per_iteration>\n");
    vmm_cdev_printf(
        cdev, "   sleep test_msecs <number_of_iterations> "
              "<milliseconds_per_iteration>\n");
    vmm_cdev_printf(
        cdev, "   sleep test_usecs <number_of_iterations> "
              "<microseconds_per_iteration>\n");
}

/** @brief `sleep` 命令的时间单位，决定调用哪个 vmm_*sleep() 接口 */
enum cmd_sleep_type {
    CMD_SLEEP_TYPE_SECS  = 0, /**< 秒（vmm_ssleep） */
    CMD_SLEEP_TYPE_MSECS = 1, /**< 毫秒（vmm_msleep） */
    CMD_SLEEP_TYPE_USECS = 2, /**< 微秒（vmm_usleep） */
};

/**
 * @brief 执行一次睡眠（`sleep secs|msecs|usecs <val>`）。
 *
 * @details 按 type 选择 vmm_ssleep()/vmm_msleep()/vmm_usleep()，这些接口基于
 *          等待队列定时器挂起当前 VCPU，因此阻塞的是执行本命令的终端线程。
 *
 * @param[in]  cdev 字符设备（当前未使用，本分支不产生输出）
 * @param[in]  type 时间单位，见 enum cmd_sleep_type
 * @param[in]  val  睡眠时长，必须为正数
 *
 * @return 睡眠完成返回 VMM_OK；`val` 小于等于 0 或 type 非法返回 VMM_ERR_INVALID
 */
static int cmd_sleep_normal(vmm_char_device_t *cdev, enum cmd_sleep_type type, int val)
{
    if (val <= 0) {
        return VMM_ERR_INVALID;
    }

    switch (type) {
        case CMD_SLEEP_TYPE_SECS:
            vmm_ssleep(val);
            break;

        case CMD_SLEEP_TYPE_MSECS:
            vmm_msleep(val);
            break;

        case CMD_SLEEP_TYPE_USECS:
            vmm_usleep(val);
            break;

        default:
            return VMM_ERR_INVALID;
    };

    return VMM_OK;
}

/**
 * @brief 多轮睡眠并统计计时精度（`sleep test_secs|test_msecs|test_usecs`）。
 *
 * @details 每轮先用 vmm_timer_timestamp()（单位纳秒）取起止时间戳，再执行
 *          对应单位的 vmm_*sleep()，随后按单位把请求时长换算成纳秒
 *          （`mult` 分别为 1000000000、1000000、1000）并打印本轮偏差；
 *          全部轮次结束后用 udiv64() 求平均偏差并打印。
 *
 * @param[in]  cdev 接收统计文本的虚拟字符设备（输出终端）
 * @param[in]  type 时间单位，见 enum cmd_sleep_type
 * @param[in]  iter 睡眠轮数，必须为正数
 * @param[in]  val  每轮的睡眠时长，必须为正数
 *
 * @return 全部轮次完成返回 VMM_OK；`iter` 或 `val` 小于等于 0、type 非法
 *         返回 VMM_ERR_INVALID
 *
 * @note `delta` 是无符号数，实测耗时小于请求时长时该减法会回绕成大数，
 *       而打印使用有符号的 `PRId64`，因此偏差以负数形式显示；回绕值同样
 *       会累加进 avgdelta，使平均值失去意义。本批为纯注释批次，未修改该代码。
 */
static int cmd_sleep_test(vmm_char_device_t *cdev, enum cmd_sleep_type type, int iter, int val)
{
    int      i;
    uint64_t delta, avgdelta = 0;
    uint64_t mult, start_tstamp, end_tstamp;

    if ((iter <= 0) || (val <= 0)) {
        return VMM_ERR_INVALID;
    }

    for (i = 0; i < iter; i++) {
        vmm_cdev_printf(cdev, "iter=%d ", i);

        switch (type) {
            case CMD_SLEEP_TYPE_SECS:
                start_tstamp = vmm_timer_timestamp();
                vmm_ssleep(val);
                end_tstamp = vmm_timer_timestamp();
                mult       = 1000000000;
                break;

            case CMD_SLEEP_TYPE_MSECS:
                start_tstamp = vmm_timer_timestamp();
                vmm_msleep(val);
                end_tstamp = vmm_timer_timestamp();
                mult       = 1000000;
                break;

            case CMD_SLEEP_TYPE_USECS:
                start_tstamp = vmm_timer_timestamp();
                vmm_usleep(val);
                end_tstamp = vmm_timer_timestamp();
                mult       = 1000;
                break;

            default:
                return VMM_ERR_INVALID;
        };

        delta = (end_tstamp - start_tstamp) - (val * mult);

        avgdelta += delta;

        vmm_cdev_printf(cdev, "delta %" PRId64 " nanoseconds\n", delta);
    }

    avgdelta = udiv64(avgdelta, (uint64_t)iter);
    vmm_cdev_printf(cdev, "average delta %" PRId64 " nanoseconds\n", avgdelta);

    return VMM_OK;
}

/**
 * @brief `sleep` 命令入口：按 token 个数与 argv[1] 分发子命令。
 *
 * @details 两种合法形式：三个 token 的 `sleep <单位> <时长>`（argv[2] 用
 *          atoi() 转换）与四个 token 的 `sleep <test_单位> <轮数> <每轮时长>`
 *          （argv[2] 为轮数、argv[3] 为每轮时长）；两个 token 时仅
 *          `sleep help` 视为成功。只要返回值非 0（含睡眠参数非法、子命令
 *          未知、token 数不为 2/3/4）就会额外打印一遍用法。
 *
 * @param[in] cdev 接收输出的虚拟字符设备（输出终端）
 * @param[in] argc 命令行 token 数（argv[0] 为 "sleep"）
 * @param[in] argv 命令行 token 数组
 *
 * @return 子命令成功返回 VMM_OK；否则返回被调用子命令的错误码
 *         或初始值 VMM_ERR_INVALID
 */
static int cmd_sleep_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    int rc = VMM_ERR_INVALID, iter, val;

    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_sleep_usage(cdev);
            rc = VMM_OK;
        }
    } else if (argc == 3) {
        val = atoi(argv[2]);

        if (strcmp(argv[1], "secs") == 0) {
            rc = cmd_sleep_normal(cdev, CMD_SLEEP_TYPE_SECS, val);
        } else if (strcmp(argv[1], "msecs") == 0) {
            rc = cmd_sleep_normal(cdev, CMD_SLEEP_TYPE_MSECS, val);
        } else if (strcmp(argv[1], "usecs") == 0) {
            rc = cmd_sleep_normal(cdev, CMD_SLEEP_TYPE_USECS, val);
        }
    } else if (argc == 4) {
        iter = atoi(argv[2]);
        val  = atoi(argv[3]);

        if (strcmp(argv[1], "test_secs") == 0) {
            rc = cmd_sleep_test(cdev, CMD_SLEEP_TYPE_SECS, iter, val);
        } else if (strcmp(argv[1], "test_msecs") == 0) {
            rc = cmd_sleep_test(cdev, CMD_SLEEP_TYPE_MSECS, iter, val);
        } else if (strcmp(argv[1], "test_usecs") == 0) {
            rc = cmd_sleep_test(cdev, CMD_SLEEP_TYPE_USECS, iter, val);
        }
    }

    if (rc) {
        cmd_sleep_usage(cdev);
    }

    return rc;
}

static vmm_command_t cmd_sleep = {
    .name  = "sleep",
    .desc  = "Make the terminal thread sleep for given time",
    .usage = cmd_sleep_usage,
    .exec  = cmd_sleep_exec,
};

/**
 * @brief 模块初始化：向命令管理器注册 `sleep` 命令。
 *
 * @return vmm_command_manager_register_cmd() 的结果（成功为 VMM_OK；
 *         已存在同名命令时为 VMM_ERR_INVALID）
 */
static int __init cmd_sleep_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_sleep);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_sleep_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_sleep);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
