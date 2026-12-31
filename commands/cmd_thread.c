/**
 * Copyright (c) 2010 Himanshu Chauhan.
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
 * @file cmd_thread.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @author Anup Patel (anup@brainfault.org)
 * @brief thread 命令的实现
 *
 * @details 向命令管理器（command manager）注册 `thread` 命令，用于查看
 *          虚拟机管理器自身的线程：`help` 打印用法，`list` 按索引遍历线程
 *          链表并打印每个线程的 ID、优先级、状态与名称。
 */

#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_threads.h>
#include <vmm_version.h>

#define MODULE_DESC      "Command thread"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_thread_init
#define MODULE_EXIT      cmd_thread_exit

/**
 * @brief 向终端打印 `thread` 命令的用法说明。
 *
 * @param[in] cdev 接收用法文本的虚拟字符设备（输出终端）
 */
static void cmd_thread_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   thread help\n");
    vmm_cdev_printf(cdev, "   thread list\n");
}

/**
 * @brief 处理 `thread list`：以表格打印当前全部 hypervisor 线程。
 *
 * @details 先用两段 40 字符分隔线夹住表头（ID、Prio、State、Name），随后取
 *          vmm_threads_count() 得到线程总数，按索引 0 到 count-1 用
 *          vmm_threads_index2thread() 逐个取出线程：状态列由
 *          vmm_threads_get_state()（其底层是线程 VCPU 的管理状态）映射为
 *          Created、Running、Sleeping、Stopped，未知状态及返回 -1 时填
 *          Invalid；名称列取自 vmm_threads_get_name()，失败时填 `(NA)`；
 *          ID 与优先级分别来自 vmm_threads_get_id() 和
 *          vmm_threads_get_priority()。
 *
 * @note 若线程在取到总数之后、按索引查询之前被销毁，
 *       vmm_threads_index2thread() 返回 NULL，此时该行退化为 ID 0、
 *       优先级 0、State 为 Invalid、Name 为 `(NA)`。
 *       本批为纯注释批次，未修改该代码。
 *
 * @param[in] cdev 接收表格文本的虚拟字符设备（输出终端）
 */
static void cmd_thread_list(vmm_char_device_t *cdev)
{
    int           rc, index, count;
    char          state[10], name[VMM_FIELD_NAME_SIZE];
    vmm_thread_t *thread_info;
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-6s %-7s %-10s %-53s\n", "ID ", "Prio", "State", "Name");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    count = vmm_threads_count();

    for (index = 0; index < count; index++) {
        thread_info = vmm_threads_index2thread(index);

        switch (vmm_threads_get_state(thread_info)) {
            case VMM_THREAD_STATE_CREATED:
                strcpy(state, "Created");
                break;

            case VMM_THREAD_STATE_RUNNING:
                strcpy(state, "Running");
                break;

            case VMM_THREAD_STATE_SLEEPING:
                strcpy(state, "Sleeping");
                break;

            case VMM_THREAD_STATE_STOPPED:
                strcpy(state, "Stopped");
                break;

            default:
                strcpy(state, "Invalid");
                break;
        }

        if ((rc = vmm_threads_get_name(name, thread_info))) {
            strcpy(name, "(NA)");
        }

        vmm_cdev_printf(cdev, " %-6d %-7d %-10s %-53s\n", vmm_threads_get_id(thread_info), vmm_threads_get_priority(thread_info), state, name);
    }

    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
}

/**
 * @brief `thread` 命令入口：分发 help 与 list 子命令。
 *
 * @details 只接受恰好两个 token 的命令行；裸命令 `thread`、未知子命令以及带
 *          多余参数的写法都只打印用法并返回失败。
 *
 * @param[in] cdev 接收输出的虚拟字符设备（输出终端）
 * @param[in] argc 命令行 token 数（argv[0] 为 "thread"）
 * @param[in] argv 命令行 token 数组
 *
 * @return help/list 执行完成返回 VMM_OK；其它情况返回 VMM_ERR_FAIL
 */
static int cmd_thread_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_thread_usage(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "list") == 0) {
            cmd_thread_list(cdev);
            return VMM_OK;
        }
    }

    cmd_thread_usage(cdev);
    return VMM_ERR_FAIL;
}

static vmm_command_t cmd_thread = {
    .name  = "thread",
    .desc  = "control commands for threads",
    .usage = cmd_thread_usage,
    .exec  = cmd_thread_exec,
};

/**
 * @brief 模块初始化：向命令管理器注册 `thread` 命令。
 *
 * @return vmm_command_manager_register_cmd() 的结果（成功为 VMM_OK；
 *         已存在同名命令时为 VMM_ERR_INVALID）
 */
static int __init cmd_thread_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_thread);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_thread_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_thread);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
