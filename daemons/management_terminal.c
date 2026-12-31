/**
 * Copyright (c) 2010 Anup Patel.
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
 * @file management_terminal.c
 * @author Anup Patel (anup@brainfault.org)
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief 管理终端守护线程的实现
 *
 * @details 管理终端是 Xvisor 自身的交互式命令行。本文件以后台线程形式运行，
 *          等待 VMM 初始化完成后循环读取命令字符串，交给命令管理器
 *          `vmm_command_manager_execute_cmdstr()` 执行。启用 CONFIG_LIBAUTH 时
 *          在命令循环外再套一层用户名/口令认证循环，并支持 logout 退回登录界面；
 *          启用 CONFIG_MTERM_HISTORY 时为输入行提供历史命令回溯。
 */

#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_delay.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_main.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_threads.h>
#include <vmm_version.h>

#ifdef CONFIG_LIBAUTH
#include <libs/libauth.h>
#endif

#define MODULE_DESC      "Management Terminal" /**< 模块描述 */
#define MODULE_AUTHOR    "Anup Patel"          /**< 模块作者 */
#define MODULE_LICENSE   "GPL"                 /**< 模块许可证 */
#define MODULE_IPRIORITY 0                      /**< 模块初始化优先级 */
#define MODULE_INIT      daemon_management_terminal_init /**< 模块初始化入口 */
#define MODULE_EXIT      daemon_management_terminal_exit /**< 模块退出入口 */

/**
 * @brief 管理终端控制块
 *
 * @details 保存管理终端线程句柄，以及（启用历史功能时）输入行的历史命令状态。
 */
static struct management_terminal_ctrl {
    vmm_thread_t *thread;        /**< 管理终端所在线程的句柄 */
#ifdef CONFIG_MTERM_HISTORY
    struct vmm_history history;  /**< 命令行历史回溯状态 */
#endif
} mtctrl;

/**
 * @brief 管理终端线程主函数：登录 + 命令读取执行循环
 *
 * @details 先每 100ms 轮询等待 `vmm_init_done()` 置位，随后进入两层循环：
 *          外层在启用 CONFIG_LIBAUTH 时负责认证（读取 user/password 并调用
 *          `authenticate_user()`，连续失败 5 次后强制休眠 15 秒并清零计数），
 *          内层打印提示符、用 `vmm_gets()` 读取一行命令、去掉行尾 `\r`，
 *          非空时以当前 stdio 字符设备为上下文调用
 *          `vmm_command_manager_execute_cmdstr()` 执行；启用认证时输入
 *          正好等于 "logout" 会跳出内层循环回到登录界面。
 *          命令字符串缓冲区位于栈上，长度为 CONFIG_MTERM_CMD_WIDTH。
 *
 * @param[in]  udata  线程私有数据（本实现未使用，创建时传入 NULL）
 * @return     固定返回 VMM_OK；正常情况下内层为 `for (;;)` 无限循环，
 *             只有认证被绕过或将来允许退出线程时才会走到返回点。
 *
 * @note       认证失败一次也不会退出线程，只打印提示并继续要求输入。
 */
static int management_terminal_main(void *udata)
{
    size_t             cmds_len;
    char               cmds[CONFIG_MTERM_CMD_WIDTH];
    vmm_char_device_t *cdev;

    /* Sleep here if initialization is not complete */
    while (!vmm_init_done()) {
        vmm_msleep(100);
    }

#ifdef CONFIG_LIBAUTH
    char     user[64];
    char     passwd[256];
    uint32_t nr_bad_login_tries = 0;
#endif

    for (;;) {
        /* Print empty line */
        vmm_printf("\n");

#ifdef CONFIG_LIBAUTH

        /* Authentication loop */
        for (;;) {
            vmm_printf("user: ");
            memset(user, 0, sizeof(user));
            memset(passwd, 0, sizeof(passwd));
            vmm_gets(user, 64, '\n', NULL, 1);
            vmm_printf("password: ");
            vmm_gets(passwd, 256, '\n', NULL, 0);
            vmm_printf("\n");

            if (authenticate_user(user, passwd) == VMM_OK) {
                break;
            } else {
                nr_bad_login_tries++;
                vmm_printf("Authentication failed.\n");
            }

            if (nr_bad_login_tries >= 5) {
                vmm_printf("Too many bad tries.\n"
                           "Please give your fingers "
                           "some rest and try again "
                           "after 15 seconds.\n");
                vmm_ssleep(15);
                nr_bad_login_tries = 0;
            }
        }

#endif

        /* Main loop of VMM */
        for (;;) {
#ifdef CONFIG_LIBAUTH
            /* Show prompt */
            vmm_printf("%s@XVisor# ", user);
#else
            vmm_printf("XVisor# ");
#endif
            memset(cmds, 0, sizeof(cmds));

            /* Get command string */
#ifdef CONFIG_MTERM_HISTORY
            vmm_gets(cmds, CONFIG_MTERM_CMD_WIDTH, '\n', &mtctrl.history, TRUE);
#else
            vmm_gets(cmds, CONFIG_MTERM_CMD_WIDTH, '\n', NULL, TRUE);
#endif

            /* Process command string */
            cmds_len = strlen(cmds);

            if (cmds_len > 0) {
                if (cmds[cmds_len - 1] == '\r') {
                    cmds[cmds_len - 1] = '\0';
                }

#ifdef CONFIG_LIBAUTH

                /* Break main loop for logout command */
                if (!strcmp(cmds, "logout")) {
                    break;
                }

#endif
                /* Execute command string */
                cdev = vmm_stdio_device();
                vmm_command_manager_execute_cmdstr(cdev, cmds, NULL);
            }
        }
    }

    return VMM_OK;
}

/**
 * @brief 模块初始化：创建并启动管理终端线程
 *
 * @details 清零控制块，（启用历史功能时）按 CONFIG_MTERM_HISTORY_SIZE 初始化历史缓冲；
 *          随后从设备树根节点下的 vmminfo 节点读取
 *          `management_terminal_priority` 与 `management_terminal_time_slice`，
 *          读取失败则分别回退为 VMM_THREAD_DEF_PRIORITY 与
 *          VMM_THREAD_DEF_TIME_SLICE；最后以该优先级和时间片创建
 *          "management_terminal" 线程并立即启动。
 *
 * @return 找不到 vmminfo 节点时返回 VMM_ERR_FAIL；线程创建成功返回 VMM_OK。
 *
 * @note   线程创建失败不会返回错误码，而是直接 `vmm_panic()`——管理终端是系统关键线程。
 * @note   读到的优先级与时间片未做范围校验即传给 `vmm_threads_create()`。
 */
static int __init daemon_management_terminal_init(void)
{
    uint32_t                management_terminal_priority;
    uint32_t                management_terminal_time_slice;
    vmm_device_tree_node_t *node;

    /* Reset the control structure */
    memset(&mtctrl, 0, sizeof(mtctrl));

#ifdef CONFIG_MTERM_HISTORY
    INIT_HISTORY(&mtctrl.history, CONFIG_MTERM_HISTORY_SIZE, CONFIG_MTERM_CMD_WIDTH);
#endif

    /* Retrive management_terminal time slice */
    node = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_VMMINFO_NODE_NAME);

    if (!node) {
        return VMM_ERR_FAIL;
    }

    if (vmm_device_tree_read_u32(node, "management_terminal_priority", &management_terminal_priority)) {
        management_terminal_priority = VMM_THREAD_DEF_PRIORITY;
    }

    if (vmm_device_tree_read_u32(node, "management_terminal_time_slice", &management_terminal_time_slice)) {
        management_terminal_time_slice = VMM_THREAD_DEF_TIME_SLICE;
    }

    vmm_device_tree_dref_node(node);

    /* Create management_terminal thread */
    mtctrl.thread =
        vmm_threads_create("management_terminal", &management_terminal_main, NULL, management_terminal_priority, management_terminal_time_slice);

    if (!mtctrl.thread) {
        vmm_panic("Creation of system critical thread failed.\n");
    }

    /* Start the management_terminal thread */
    vmm_threads_start(mtctrl.thread);

    return VMM_OK;
}

/**
 * @brief 模块退出：停止并销毁管理终端线程
 *
 * @details 依次调用 `vmm_threads_stop()` 与 `vmm_threads_destroy()` 处理
 *          `mtctrl.thread`。由于线程主循环是 `for (;;)`，实际只有在外层
 *          循环能够退出时 stop 才会返回。
 *
 * @note   未判空 `mtctrl.thread`，也未在退出时清空 `mtctrl`。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static void __exit daemon_management_terminal_exit(void)
{
    vmm_threads_stop(mtctrl.thread);

    vmm_threads_destroy(mtctrl.thread);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
