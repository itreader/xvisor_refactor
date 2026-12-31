/**
 * Copyright (c) 2016 Open Wide
 *               2016 Institut de Recherche Technologique SystemX
 *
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
 * @file cmd_gpio.c
 * @author Jean Guyomarc'h (jean.guyomarch@openwide.fr)
 * @brief gpio 命令的实现
 *
 * @details 向命令管理器注册 `gpio` 命令，提供三个子命令：`help`（打印用法）、
 *          `list`（转储 GPIO 芯片）与 `set`（设置单个 GPIO 的方向与输出值）。
 *          实际访问通过 Linux 兼容的 gpiolib 接口（`gpio_direction_input()`、
 *          `gpio_direction_output()`、`__gpio_get_value()`、`gpiolib_dump()`）完成。
 *          本命令仅在 `CONFIG_GPIOLIB` 打开时才参与构建
 *          （见 `commands/openconf.cfg` 的 `CONFIG_CMD_GPIO` 依赖）。
 */

#include <libs/stringlib.h>
#include <linux/gpio.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_version.h>

/** @name 模块元信息
 * @{
 */
#define MODULE_DESC      "Command gpio"      /**< 模块描述 */
#define MODULE_AUTHOR    "Jean Guyomarc'h"   /**< 模块作者 */
#define MODULE_LICENSE   "GPL"               /**< 模块许可证 */
#define MODULE_IPRIORITY 0                   /**< 模块初始化优先级 */
#define MODULE_INIT      cmd_gpio_init       /**< 模块入口函数 */
#define MODULE_EXIT      cmd_gpio_exit       /**< 模块退出函数 */
/** @} */

/**
 * @brief          打印 gpio 命令的帮助信息
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      argc 当前未使用
 * @param[in]      argv 当前未使用
 *
 * @return         恒返回 VMM_OK
 *
 * @details 逐行输出 `help`、`list`、`set` 三个子命令的用法。签名与子命令回调
 *          统一，因此保留 `argc`/`argv` 形参但不读取。
 */
static int cmd_gpio_help(vmm_char_device_t *cdev, int argc, char **argv)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   gpio help - Displays the help\n");
    vmm_cdev_printf(cdev, "   gpio list - Displays the GPIOs\n");
    vmm_cdev_printf(cdev, "   gpio set ID {in,out} [1/0] - Set direction and value\n");
    return VMM_OK;
}

/**
 * @brief          打印 gpio 命令的用法
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 *
 * @details 直接复用 cmd_gpio_help()（`argc` 传 0、`argv` 传 NULL，二者均未被读取）。
 *          该函数同时充当 vmm_command_t 的 `usage` 回调，以及命令执行失败时的提示。
 */
static void cmd_gpio_usage(vmm_char_device_t *cdev)
{
    cmd_gpio_help(cdev, 0, NULL);
}

/**
 * @brief          执行 `gpio list` 子命令，转储全部 GPIO 芯片
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      argc 子命令参数个数，仅允许为 1（即只有 `list` 本身）
 * @param[in]      argv 子命令参数数组，当前未使用
 *
 * @return         成功返回 VMM_OK；`argc != 1` 时打印 “*** Invalid use of command”
 *                 并返回 VMM_ERR_FAIL
 *
 * @details 参数校验通过后调用 gpiolib_dump()，由后者遍历 `gpio_chips` 链表，
 *          打印每个芯片的编号区间（`base`~`base + ngpio - 1`）、父设备、标签、
 *          是否可睡眠，并调用芯片的 `dbg_show`（为空时用 `gpiolib_dbg_show`）
 *          输出各引脚状态。
 *
 * @note gpiolib_dump() 的形参类型是 `struct seq_file *`，此处传入的是
 *       `vmm_char_device_t *`；之所以能正常工作，是因为 `seq_printf()` 在
 *       `linux/seq_file.h` 中被定义为 `vmm_cdev_printf()`，`seq_file` 指针仅作为
 *       不透明输出句柄使用。另外本函数未检查 gpiolib_dump() 的返回值。
 *       本批为纯注释批次，未修改该代码。
 */
static int cmd_gpio_list(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc != 1) {
        vmm_cdev_printf(cdev, "*** Invalid use of command\n");
        return VMM_ERR_FAIL;
    }

    gpiolib_dump(cdev);
    return VMM_OK;
}

/**
 * @brief          执行 `gpio set` 子命令，设置 GPIO 方向并按需读取或驱动电平
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      argc 子命令参数个数：2 表示只给编号，3 表示设置输入方向，
 *                      4 表示设置输出方向与电平；其余取值判为用法错误
 * @param[in]      argv 子命令参数数组：`argv[0]` 为 `set`，`argv[1]` 为 GPIO 编号，
 *                      `argv[2]` 为方向字符串 `in`/`out`，`argv[3]` 为输出电平
 *
 * @return         成功返回 VMM_OK；`argc` 不在 2~4 之间，或 `argc == 3` 时方向不是
 *                 `in`、`argc == 4` 时方向不是 `out`，均打印
 *                 “*** Invalid use of command” 并返回 VMM_ERR_FAIL；
 *                 方向设置接口返回非 0 时打印 “*** Error: `rc`” 并返回 VMM_ERR_FAIL；
 *                 `argc == 2` 不执行任何动作却返回 VMM_OK（见下方 @note）
 *
 * @details 编号与电平都用 atoi() 解析，即只识别十进制（`0x10` 会被解析成 0），
 *          非数字串解析为 0 且不会被检出。
 *          - `argc == 3`：要求方向为 `in`，调用 gpio_direction_input()，
 *            成功后用 `__gpio_get_value()` 读取原始电平并以 “value = `n`” 打印；
 *          - `argc == 4`：要求方向为 `out`，把 `argv[3]` 作为初始电平传给
 *            gpio_direction_output()，不做回读。
 *          两个方向接口最终经 `gpio_to_desc()` 换算描述符：编号越界时会告警并
 *          返回 `NULL`，使 `gpiod_direction_input()`/`gpiod_direction_output_raw()`
 *          返回 `-EINVAL`，从而走打印错误分支；`__gpio_get_value()` 收到 `NULL`
 *          描述符则直接返回 0，因此打印的是 “value = 0”。
 *
 * @note `gpio` 与 `val` 是 `uint32_t`，负数编号（如 `-1`）会被回绕成极大值而不是
 *       被拒绝。
 * @note 参数下限只保证 `argc >= 2`，但随后无条件读取 `argv[2]`。命令解析器
 *       （`vmm_command_manager_execute_cmdstr()`）不会在 `argv[argc]` 之后补 `NULL`，
 *       因此 `gpio set <ID>`（子命令 `argc == 2`）会越界读并把未初始化的栈指针交给
 *       strcmp()；即使比较成功，由于只有 `argc == 3`/`argc == 4` 分支执行动作，
 *       该形式也不会产生任何效果，仍返回 VMM_OK。
 *       本批为纯注释批次，未修改该代码。
 */
static int cmd_gpio_set(vmm_char_device_t *cdev, int argc, char **argv)
{
    const char *ptr;

    enum {
        GPIO_INVALID, /**< 方向字符串不属于 `in`/`out` */
        GPIO_IN,      /**< 输入方向 */
        GPIO_OUT      /**< 输出方向 */
    } dir = GPIO_INVALID;

    uint32_t gpio; /**< GPIO 全局编号 */
    uint32_t val;  /**< 输出电平（任意非 0 视为高） */
    int      rc;   /**< 底层接口返回值或读回的电平 */

    if ((argc < 2) || (argc > 4)) {
        goto fail;
    }

    gpio = atoi(argv[1]);
    ptr  = argv[2];

    if ((strcmp(ptr, "in") == 0)) {
        dir = GPIO_IN;
    } else if (strcmp(ptr, "out") == 0) {
        dir = GPIO_OUT;
    }

    if (argc == 3) {
        if (dir != GPIO_IN) {
            goto fail;
        }

        rc = gpio_direction_input(gpio);

        if (rc) {
            vmm_cdev_printf(cdev, "*** Error: %i\n", rc);
            return VMM_ERR_FAIL;
        }

        rc = __gpio_get_value(gpio);
        vmm_cdev_printf(cdev, "value = %d\n", rc);
    } else if (argc == 4) {
        if (dir != GPIO_OUT) {
            goto fail;
        }

        ptr = argv[3];
        val = atoi(ptr);
        rc  = gpio_direction_output(gpio, val);

        if (rc) {
            vmm_cdev_printf(cdev, "*** Error: %i\n", rc);
            return VMM_ERR_FAIL;
        }
    }

    return VMM_OK;
fail:
    vmm_cdev_printf(cdev, "*** Invalid use of command\n");
    return VMM_ERR_FAIL;
}

/**
 * @brief          `gpio` 命令的入口分发
 *
 * @param[in]      cdev 输出目标字符设备（终端）
 * @param[in]      argc 参数个数，`argv[0]` 为命令名 `gpio`
 * @param[in]      argv 参数数组，`argv[1]` 为子命令名
 *
 * @return         命中子命令时透传该子命令回调的返回值；
 *                 不带子命令（`argc == 1`）或子命令未知时打印用法并返回
 *                 VMM_ERR_FAIL
 *
 * @details 在 `cmds` 表里按名字匹配 `argv[1]`，命中后以“去掉命令名”的参数表调用
 *          回调，即传入 `argc - 1` 与 `argv + 1`（此时 `argv[0]` 变成子命令名）。
 *          返回 VMM_ERR_FAIL 会由命令管理器额外打印一行
 *          “Error: command gpio failed (code -1)”。
 *
 * @note `argc == 1` 与未匹配两种情形共用表尾 `NULL` 项自然退出后落到 `done`，
 *       因此不会读取 `argv[1]`。
 */
static int cmd_gpio_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    struct {
        const char *name;                                                             /**< 子命令名 */
        int (*func)(vmm_char_device_t *cdev, int argc, char **argv);                   /**< 子命令回调 */
    } const cmds[] = {
        {"help", cmd_gpio_help},
        {"list", cmd_gpio_list},
        {"set",  cmd_gpio_set },
        {NULL,   NULL         }
    };

    uint32_t idx = 0; /**< 当前扫描到的表项下标 */

    if (argc == 1) {
        goto done;
    }

    while (cmds[idx].name) {
        if (strcmp(argv[1], cmds[idx].name) == 0) {
            return cmds[idx].func(cdev, argc - 1, argv + 1);
        }

        idx++;
    }

done:
    cmd_gpio_usage(cdev);
    return VMM_ERR_FAIL;
}

/**
 * @brief gpio 命令的注册描述表
 *
 * @details `name` 为命令名 `gpio`，`desc` 为 `help` 列表里的说明，
 *          `usage`/`exec` 分别指向本文件的用法输出与分发入口。
 *          `head` 链表节点与 `signature` 等字段由命令管理器注册时维护。
 */
static vmm_command_t cmd_gpio = {
    .name  = "gpio",
    .desc  = "Interact with GPIOs",
    .usage = cmd_gpio_usage,
    .exec  = cmd_gpio_exec,
};

/**
 * @brief          模块初始化：把 gpio 命令注册进命令管理器
 *
 * @return         透传 vmm_command_manager_register_cmd() 的返回值：
 *                 VMM_OK 表示注册成功，VMM_ERR_INVALID 表示同名命令已存在
 */
static int __init cmd_gpio_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_gpio);
}

/**
 * @brief          模块退出：从命令管理器注销 gpio 命令
 *
 * @details 注销返回值被忽略：模块卸载路径上命令一定已注册，
 *          因此不处理失败情况。
 */
static void __exit cmd_gpio_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_gpio);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
