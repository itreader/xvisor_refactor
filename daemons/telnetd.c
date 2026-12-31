/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file telnetd.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 基于 Telnet 的管理终端守护线程实现
 *
 * @details 本文件在 netstack 之上实现一个 TCP 监听服务（默认端口 23），把
 *          管理终端搬到网络上：为 Telnet 会话准备一个"私有字符设备"
 *          （名称 telnetd，但不注册进字符设备表，避免被其它模块当成 stdio 使用），
 *          用发送/接收环形缓冲解耦 VMM 打印与 socket 收发，并复用
 *          `vmm_command_manager_execute_cmdstr()` 执行命令。
 *          会话一旦读写失败即置 disconnected 标志，各环形缓冲操作在断开时直接返回。
 */

#include <libs/netstack.h>
#include <libs/stringlib.h>
#include <vmm_char_device.h>
#include <vmm_command_manager.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>
#include <vmm_threads.h>
#include <vmm_version.h>
#include <vmm_workqueue.h>

#define MODULE_DESC      "Telnet Management Terminal" /**< 模块描述 */
#define MODULE_AUTHOR    "Anup Patel"                 /**< 模块作者 */
#define MODULE_LICENSE   "GPL"                        /**< 模块许可证 */
#define MODULE_IPRIORITY (NETSTACK_IPRIORITY + 1)     /**< 初始化优先级：紧随 netstack 之后 */
#define MODULE_INIT      daemon_telnetd_init          /**< 模块初始化入口 */
#define MODULE_EXIT      daemon_telnetd_exit         /**< 模块退出入口 */

#undef TELNETD_DEBUG

#if defined(TELNETD_DEBUG)
#define TELNETD_DPRINTF(msg...) vmm_printf(msg) /**< 调试打开：经 stdio 打印调试信息 */
#else
#define TELNETD_DPRINTF(msg...)                 /**< 调试关闭：展开为空 */
#endif

#define TELNETD_TX_BUFFER_SIZE 1024                       /**< 发送环形缓冲容量（字节） */
#define TELNETD_RX_BUFFER_SIZE (CONFIG_TELNETD_CMD_WIDTH) /**< 接收环形缓冲容量（字节） */

/**
 * @brief Telnet 管理终端控制块
 *
 * @details 保存监听 socket、当前会话 socket、断开标志、收发环形缓冲，以及 Telnet
 *          会话专用的私有字符设备与其状态标记。`lock` 保护 disconnected 标志与
 *          两个环形缓冲的头/尾/计数；socket 本身的收发放在锁外进行。
 */
static struct telnetd_ctrl {
    uint32_t                port;      /**< TCP 监听端口，取自设备树 telnetd_port，缺省 23 */
    struct netstack_socket *sk;        /**< 监听 socket（TCP） */

    struct netstack_socket *active_sk; /**< 当前活动会话的 socket，无会话时为 NULL */

    vmm_spinlock_t lock;         /**< 保护断开标志与收发环形缓冲的自旋锁 */
    bool           disconnected; /**< 当前会话是否已断开 */
    uint32_t       tx_buf_head;  /**< 发送环形缓冲读下标 */
    uint32_t       tx_buf_tail;  /**< 发送环形缓冲写下标 */
    uint32_t       tx_buf_count; /**< 发送环形缓冲中的有效字节数 */
    uint8_t       *tx_buf;       /**< 发送环形缓冲数据区 */
    uint32_t       rx_buf_head;  /**< 接收环形缓冲读下标 */
    uint32_t       rx_buf_tail;  /**< 接收环形缓冲写下标 */
    uint32_t       rx_buf_count; /**< 接收环形缓冲中的有效字节数 */
    uint8_t       *rx_buf;       /**< 接收环形缓冲数据区 */

    bool              cdev_ingets;    /**< 是否正处于 vmm_cgets() 读行期间（决定写操作是否立即 flush） */
    bool              cdev_incmdexec; /**< 是否正在执行命令 */
    vmm_char_device_t cdev;           /**< 会话专用字符设备（不注册进字符设备表） */
    vmm_thread_t     *main_thread;    /**< telnetd 主线程句柄 */

#ifdef CONFIG_TELNETD_HISTORY
    struct vmm_history history; /**< 命令行历史回溯状态 */
#endif
} tdctrl;

/**
 * @brief 加锁读取当前会话的断开标志
 * @return 已断开返回 TRUE；会话仍有效返回 FALSE
 */
static bool telnetd_check_disconnected(void)
{
    bool        ret;
    irq_flags_t flags;

    /* Lock connection state */
    vmm_spin_lock_irq_save(&tdctrl.lock, flags);

    ret = tdctrl.disconnected;

    /* Unlock connection state */
    vmm_spin_unlock_irq_restore(&tdctrl.lock, flags);

    return ret;
}

/**
 * @brief 置位断开标志，标记当前 Telnet 会话已失效
 * @details 在 `tdctrl.lock` 保护下把 `tdctrl.disconnected` 设为 TRUE；
 *          不触碰收发缓冲的头/尾/计数，因此残留数据要等下一次
 *          `telnetd_clear_disconnected()` 才被清零。
 */
static void telnetd_set_disconnected(void)
{
    irq_flags_t flags;

    /* Lock connection state */
    vmm_spin_lock_irq_save(&tdctrl.lock, flags);

    tdctrl.disconnected = TRUE;

    /* Unlock connection state */
    vmm_spin_unlock_irq_restore(&tdctrl.lock, flags);
}

/**
 * @brief 接受新会话：清除断开标志并重置两个环形缓冲
 * @details 在 `tdctrl.lock` 保护下把 `tdctrl.disconnected` 设为 FALSE，
 *          并把发送/接收缓冲的 head、tail、count 一并清零（只清索引，
 *          不 memset 缓冲内容）。由 `telnetd_main()` 在 accept 成功后调用。
 */
static void telnetd_clear_disconnected(void)
{
    irq_flags_t flags;

    /* Lock connection state */
    vmm_spin_lock_irq_save(&tdctrl.lock, flags);

    tdctrl.disconnected = FALSE;

    /* Clear Tx buffer */
    tdctrl.tx_buf_head = tdctrl.tx_buf_tail = tdctrl.tx_buf_count = 0;

    /* Clear Rx buffer */
    tdctrl.rx_buf_head = tdctrl.rx_buf_tail = tdctrl.rx_buf_count = 0;

    /* Unlock connection state */
    vmm_spin_unlock_irq_restore(&tdctrl.lock, flags);
}

/**
 * @brief 把待发送数据写入发送环形缓冲
 *
 * @details 持锁期间逐字节把 `src` 拷入 `tdctrl.tx_buf`，写下标到达容量末尾时回绕。
 *          会话已断开时直接返回；缓冲写满（`tx_buf_count` 达到
 *          TELNETD_TX_BUFFER_SIZE）时停止拷贝，因此超出容量的尾部字节被静默丢弃，
 *          调用方无法得知实际入队长度。
 *
 * @param[in] src 待发送数据
 * @param[in] len 待发送字节数
 *
 * @note 调用者（`telnetd_char_device_write()`）随后仍会按完整 `len` 返回写入长度。
 */
static void telnetd_fill_tx_buffer(uint8_t *src, uint32_t len)
{
    uint32_t    tx_count;
    irq_flags_t flags;

    /* Lock connection state */
    vmm_spin_lock_irq_save(&tdctrl.lock, flags);

    /* If disconnected then just return */
    if (tdctrl.disconnected) {
        vmm_spin_unlock_irq_restore(&tdctrl.lock, flags);
        return;
    }

    /* Enqueue to Tx buffer*/
    tx_count = 0;

    while ((tx_count < len) && (tdctrl.tx_buf_count < TELNETD_TX_BUFFER_SIZE)) {
        tdctrl.tx_buf[tdctrl.tx_buf_tail] = src[tx_count];

        tdctrl.tx_buf_tail++;

        if (tdctrl.tx_buf_tail >= TELNETD_TX_BUFFER_SIZE) {
            tdctrl.tx_buf_tail = 0;
        }

        tdctrl.tx_buf_count++;

        tx_count++;
    }

    /* Unlock connection state */
    vmm_spin_unlock_irq_restore(&tdctrl.lock, flags);
}

#define TELNETD_MAX_FLUSH_SIZE 128 /**< 单次 flush 从环形缓冲取出并写 socket 的最大字节数 */

/**
 * @brief 把发送环形缓冲里的数据排空写入当前会话 socket
 *
 * @details 循环执行：持锁取出至多 TELNETD_MAX_FLUSH_SIZE 字节（读下标到达容量末尾
 *          时回绕并递减计数）→ 释放锁 → 在无锁状态下调用
 *          `netstack_socket_write(tdctrl.active_sk, ...)`。取不到数据（缓冲已空）
 *          时结束；socket 写失败则调用 `telnetd_set_disconnected()` 标记断开后返回。
 *          会话已断开时直接返回。
 *
 * @note 锁只在搬数据期间持有，socket 写在锁外，避免长时间持锁；
 *       代价是并发断开时可能对已失效的 `active_sk` 发起一次写操作。
 */
static void telnetd_flush_tx_buffer(void)
{
    int         rc;
    uint32_t    tx_count;
    irq_flags_t flags;
    uint8_t     tx_buf[TELNETD_MAX_FLUSH_SIZE];

    for (;;) {
        /* Lock connection state */
        vmm_spin_lock_irq_save(&tdctrl.lock, flags);

        /* If disconnected then return */
        if (tdctrl.disconnected) {
            vmm_spin_unlock_irq_restore(&tdctrl.lock, flags);
            return;
        }

        /* Get data from Tx buffer */
        tx_count = 0;

        while (tdctrl.tx_buf_count && (tx_count < TELNETD_MAX_FLUSH_SIZE)) {
            tx_buf[tx_count] = tdctrl.tx_buf[tdctrl.tx_buf_head];
            tdctrl.tx_buf_head++;

            if (tdctrl.tx_buf_head >= TELNETD_TX_BUFFER_SIZE) {
                tdctrl.tx_buf_head = 0;
            }

            tdctrl.tx_buf_count--;
            tx_count++;
        }

        /* Unlock connection state */
        vmm_spin_unlock_irq_restore(&tdctrl.lock, flags);

        /* Transmit the pending Tx data */
        if (tx_count) {
            rc = netstack_socket_write(tdctrl.active_sk, &tx_buf[0], tx_count);

            if (rc) {
                telnetd_set_disconnected();
                TELNETD_DPRINTF("%s: Socket write failed\n", __func__);
                return;
            }
        } else {
            return;
        }
    }
}

/**
 * @brief 从会话 socket 收取数据并填入接收环形缓冲
 *
 * @details 先在持锁检查两个提前返回条件：会话已断开，或接收缓冲仍有未被
 *          `telnetd_dequeue_rx_buffer()` 取走的数据；随后**释放锁**调用
 *          `netstack_socket_recv(tdctrl.active_sk, &buf, -1)` 取一个 socket 缓冲，
 *          再重新持锁，用 `netstack_socket_nextbuf()` 遍历该会话的后续分片，
 *          逐字节拷入 `tdctrl.rx_buf`（写下标到达 TELNETD_RX_BUFFER_SIZE 时回绕），
 *          最后无条件调用 `netstack_socket_freebuf()` 归还缓冲。
 *          收包超时（VMM_ERR_TIMEDOUT）只打印调试信息并返回；其它错误置断开标志后返回。
 *
 * @note 回绕分支里写的是 `tdctrl.tx_buf_tail = 0`，而非本次拷贝所用的
 *       `tdctrl.rx_buf_tail`：一旦接收数据恰好跨过缓冲末尾，`rx_buf_tail`
 *       不会回绕而是继续越界写入，同时污染发送缓冲的下标。
 *       本批为纯注释批次，未修改该代码。
 */
static void telnetd_fill_rx_buffer(void)
{
    int                        rc;
    uint32_t                   rx_count;
    irq_flags_t                flags;
    struct netstack_socket_buf buf;

    /* Lock connection state */
    vmm_spin_lock_irq_save(&tdctrl.lock, flags);

    /* If disconnected then return */
    if (tdctrl.disconnected) {
        vmm_spin_unlock_irq_restore(&tdctrl.lock, flags);
        return;
    }

    /* If rx buffer not empty then return */
    if (tdctrl.rx_buf_count) {
        vmm_spin_unlock_irq_restore(&tdctrl.lock, flags);
        return;
    }

    /* Unlock connection state */
    vmm_spin_unlock_irq_restore(&tdctrl.lock, flags);

    /* Recieve netstack socket buffer */
    rc = netstack_socket_recv(tdctrl.active_sk, &buf, -1);

    if (rc == VMM_ERR_TIMEDOUT) {
        TELNETD_DPRINTF("%s: Socket read timedout\n", __func__);
        return;
    } else if (rc) {
        telnetd_set_disconnected();
        TELNETD_DPRINTF("%s: Socket read failed (error %d)\n", __func__, rc);
        return;
    }

    /* Lock connection state */
    vmm_spin_lock_irq_save(&tdctrl.lock, flags);

    /* Fill Rx buffer */
    do {
        rx_count = 0;

        while ((rx_count < buf.len) && (tdctrl.rx_buf_count < TELNETD_RX_BUFFER_SIZE)) {
            tdctrl.rx_buf[tdctrl.rx_buf_tail] = ((uint8_t *)buf.data)[rx_count];

            tdctrl.rx_buf_tail++;

            if (tdctrl.rx_buf_tail >= TELNETD_RX_BUFFER_SIZE) {
                tdctrl.tx_buf_tail = 0;
            }

            tdctrl.rx_buf_count++;

            rx_count++;
        }
    } while (!(rc = netstack_socket_nextbuf(&buf)));

    /* Unlock connection state */
    vmm_spin_unlock_irq_restore(&tdctrl.lock, flags);

    /* Free netstack socket buffer */
    netstack_socket_freebuf(&buf);
}

/**
 * @brief 从接收环形缓冲取走最多 len 字节
 *
 * @details 持锁期间把至多 `len` 字节（且不超过当前 `rx_buf_count`）从
 *          `tdctrl.rx_buf` 拷到 `dest`，读下标到达 TELNETD_RX_BUFFER_SIZE 时回绕，
 *          同时递减缓冲计数。
 *
 * @param[out] dest 接收缓冲区
 * @param[in]  len  dest 可容纳的字节数
 * @return 实际取出的字节数；会话已断开时不拷贝任何数据，改为在 `dest[0]`
 *         写入一个换行并返回 1（让上层的按行读取能够收敛返回）
 *
 * @note 断开分支会直接写 `dest[0]`，未检查 `len` 是否为 0。
 * @note 回绕分支写的是 `tdctrl.tx_buf_head`，而非 `tdctrl.rx_buf_head`：
 *       跨过缓冲末尾后 `rx_buf_head` 不再回绕，会越界读取并污染发送缓冲下标。
 *       本批为纯注释批次，未修改该代码。
 */
static uint32_t telnetd_dequeue_rx_buffer(uint8_t *dest, uint32_t len)
{
    uint32_t    i, rx_count;
    irq_flags_t flags;

    /* Lock connection state */
    vmm_spin_lock_irq_save(&tdctrl.lock, flags);

    /* If disconnected then return */
    if (tdctrl.disconnected) {
        vmm_spin_unlock_irq_restore(&tdctrl.lock, flags);
        dest[0] = '\n';
        return 1;
    }

    /* Dequeue from Rx buffer */
    rx_count = tdctrl.rx_buf_count;

    if (rx_count) {
        if (len < rx_count) {
            rx_count = len;
        }

        for (i = 0; i < rx_count; i++) {
            dest[i] = tdctrl.rx_buf[tdctrl.rx_buf_head];

            tdctrl.rx_buf_head++;

            if (tdctrl.rx_buf_head >= TELNETD_RX_BUFFER_SIZE) {
                tdctrl.tx_buf_head = 0;
            }

            tdctrl.rx_buf_count--;
        }
    }

    /* Unlock connection state */
    vmm_spin_unlock_irq_restore(&tdctrl.lock, flags);

    return rx_count;
}

/**
 * @brief Telnet 会话字符设备的写操作：入发送缓冲并按需 flush
 *
 * @details 先把数据交给 `telnetd_fill_tx_buffer()`；随后扫描本次写入中是否含
 *          `\n` 或 `\r`，只要处于 `vmm_cgets()` 读行期间（`cdev_ingets`）或检测到
 *          换行，就调用 `telnetd_flush_tx_buffer()` 真正发出。
 *
 * @param[in] cdev   字符设备（本实现固定使用全局 `tdctrl.cdev`，未读取该参数）
 * @param[in] src    待写出的数据
 * @param[in] len    待写出的字节数
 * @param[in] off    读写偏移（未使用，telnetd 是无定位语义的终端）
 * @param[in] sleep  是否允许睡眠；为 FALSE 时 `BUG_ON` 直接判定为调用者 bug
 * @return 固定返回入参 `len`，不反映实际入队或发出的字节数
 */
static uint32_t telnetd_char_device_write(vmm_char_device_t *cdev, uint8_t *src, size_t len, off_t __unused *off, bool sleep)
{
    uint32_t i;
    bool     flush_needed = FALSE;

    /* We have bug if write() called in non-sleepable context */
    BUG_ON(!sleep);

    /* Fill the Tx buffer */
    telnetd_fill_tx_buffer(src, len);

    /* Check if we have new-line character in Tx */
    for (i = 0; i < len; i++) {
        if (src[i] == '\n' || src[i] == '\r') {
            flush_needed = TRUE;
        }
    }

    /* If required flush then flush Tx buffer */
    if (tdctrl.cdev_ingets || flush_needed) {
        telnetd_flush_tx_buffer();
    }

    return len;
}

/**
 * @brief Telnet 会话字符设备的读操作：收包后从接收缓冲取数据
 *
 * @details 先调用 `telnetd_fill_rx_buffer()` 尝试收取网络侧数据（接收缓冲非空时
 *          该函数直接返回，故不会覆盖未读走的内容），再调用
 *          `telnetd_dequeue_rx_buffer()` 取走最多 `len` 字节。
 *
 * @param[in]  cdev   字符设备（未读取，实际使用全局 `tdctrl.cdev`）
 * @param[out] dest   读取缓冲区
 * @param[in]  len    dest 可容纳的字节数
 * @param[in]  off    读写偏移（未使用）
 * @param[in]  sleep  是否允许睡眠；为 FALSE 时 `BUG_ON` 直接判定为调用者 bug
 * @return 实际读到的字节数（来自 `telnetd_dequeue_rx_buffer()`）
 *
 * @note 本函数自身不睡眠；缓冲为空时直接返回 0，是否等待由 netstack 的
 *       `netstack_socket_recv()` 语义（此处超时参数传 -1）决定。
 */
static uint32_t telnetd_char_device_read(vmm_char_device_t *cdev, uint8_t *dest, size_t len, off_t __unused *off, bool sleep)
{
    /* We have bug if read() called in non-sleepable context */
    BUG_ON(!sleep);

    /* Fill Rx buffer */
    telnetd_fill_rx_buffer();

    /* Dequeue from Rx buffer */
    return telnetd_dequeue_rx_buffer(dest, len);
}

/**
 * @brief Telnet 会话的命令过滤回调：禁止 vserial bind / vserial dump
 *
 * @details 作为 `vmm_command_manager_execute_cmdstr()` 的 filter 参数使用，
 *          返回 TRUE 会让命令管理器跳过该命令并打印提示。
 *          判定条件为 argv[0]=="vserial" 且 argv[1] 为 "bind" 或 "dump"。
 *
 * @param[in] cdev 执行命令的字符设备（未使用）
 * @param[in] argc 参数个数
 * @param[in] argv 参数数组，argv[0] 为命令名
 * @return 需要屏蔽该命令返回 TRUE；其余返回 FALSE
 *
 * @note 之所以屏蔽：这两个子命令会把 Telnet 会话的输入输出直接接到 guest
 *       串口上，绕过本守护线程的命令循环与收发缓冲。
 * @note `argc > 1` 已保证 argv[1] 可读；命令名与子命令名都要求整词相等。
 */
static bool telnetd_cmd_filter(vmm_char_device_t *cdev, int argc, char **argv)
{
    if ((argc > 1) && !strcmp(argv[0], "vserial") && (!strcmp(argv[1], "bind") || !strcmp(argv[1], "dump"))) {
        /* Filter out "vserial bind" and "vserial dump" commands */
        return TRUE;
    }

    return FALSE;
}

/**
 * @brief telnetd 主线程：监听端口并按会话运行管理终端命令循环
 *
 * @details 分配 TCP socket → `netstack_socket_bind()` 绑定 `tdctrl.port` →
 *          `netstack_socket_listen()` 进入监听；此后无限循环接受连接：
 *          `netstack_socket_accept()` 取回 `tdctrl.active_sk`，调用
 *          `telnetd_clear_disconnected()` 清标志并复位收发缓冲，通过
 *          `vmm_cdev_printf()` / `vmm_cdev_print_version()` 打印横幅与版本并 flush；
 *          内层只要未断开就反复打印 "XVisor# " 提示符、flush、用
 *          `vmm_cgets()`（读取期间置 `cdev_ingets`，启用历史时传入 history）读入一行，
 *          去掉行尾 `\r`，非空时在 `cdev_incmdexec` 保护下调用
 *          `vmm_command_manager_execute_cmdstr(&tdctrl.cdev, cmds, telnetd_cmd_filter)`，
 *          每个阶段之后都 flush 一次并复查断开标志。会话断开后关闭并释放
 *          `active_sk`，回到 accept 等待下一个连接。
 *          bind/listen/accept 任一步失败都跳到 fail1/fail 清理监听 socket 后返回。
 *
 * @param[in] data 线程私有数据（未使用，创建时传入 NULL）
 * @return socket 分配失败返回 VMM_ERR_NOMEM；bind/listen/accept 失败返回
 *         netstack 对应的错误码；正常情况下主循环不退出，函数尾部的
 *         `rc = VMM_OK` 实际不可达。
 *
 * @note 命令缓冲区 cmds 位于栈上，长度为 CONFIG_TELNETD_CMD_WIDTH。
 * @note 只支持串行会话：新连接必须等前一个连接断开后才会被 accept。
 */
static int telnetd_main(void *data)
{
    int    rc;
    size_t cmds_len;
    char   cmds[CONFIG_TELNETD_CMD_WIDTH];

    /* Create a new socket. */
    tdctrl.sk = netstack_socket_alloc(NETSTACK_SOCKET_TCP);

    if (!tdctrl.sk) {
        return VMM_ERR_NOMEM;
    }

    /* Bind socket to port number */
    rc = netstack_socket_bind(tdctrl.sk, NULL, tdctrl.port);

    if (rc) {
        goto fail;
    }

    /* Tell socket to go into listening mode. */
    rc = netstack_socket_listen(tdctrl.sk);

    if (rc) {
        goto fail1;
    }

    while (1) {
        TELNETD_DPRINTF("%s: Grab new conn.\n", __func__);

        /* Grab new connect request. */
        rc = netstack_socket_accept(tdctrl.sk, &tdctrl.active_sk);

        if (rc) {
            goto fail1;
        }

        /* Clear disconnected flag */
        telnetd_clear_disconnected();

        /* Telnetd Banner */
        vmm_cdev_printf(&tdctrl.cdev, "Connected to Xvisor Telnet daemon\n");

        /* Flush Tx buffer */
        telnetd_flush_tx_buffer();

        /* Print version string */
        vmm_cdev_print_version(&tdctrl.cdev);

        /* Flush Tx buffer */
        telnetd_flush_tx_buffer();

        while (!telnetd_check_disconnected()) {
            /* Show prompt */
            vmm_cdev_printf(&tdctrl.cdev, "XVisor# ");

            /* Flush Tx & Check disconnected */
            telnetd_flush_tx_buffer();

            if (telnetd_check_disconnected()) {
                break;
            }

            /* Get command string */
            memset(cmds, 0, sizeof(cmds));
            tdctrl.cdev_ingets = TRUE;
#ifdef CONFIG_TELNETD_HISTORY
            vmm_cgets(&tdctrl.cdev, cmds, CONFIG_TELNETD_CMD_WIDTH, '\n', &tdctrl.history, TRUE);
#else
            vmm_cgets(&tdctrl.cdev, cmds, CONFIG_TELNETD_CMD_WIDTH, '\n', NULL, TRUE);
#endif
            tdctrl.cdev_ingets = FALSE;

            /* Flush Tx & Check disconnected */
            telnetd_flush_tx_buffer();

            if (telnetd_check_disconnected()) {
                break;
            }

            /* Process command string */
            cmds_len = strlen(cmds);

            if (cmds_len > 0) {
                if (cmds[cmds_len - 1] == '\r') {
                    cmds[cmds_len - 1] = '\0';
                }

                tdctrl.cdev_incmdexec = TRUE;
                vmm_command_manager_execute_cmdstr(&tdctrl.cdev, cmds, telnetd_cmd_filter);
                tdctrl.cdev_incmdexec = FALSE;
            }

            /* Flush Tx & Check disconnected */
            telnetd_flush_tx_buffer();

            if (telnetd_check_disconnected()) {
                break;
            }
        }

        TELNETD_DPRINTF("%s: Close conn.\n", __func__);

        /* Close current connection */
        netstack_socket_close(tdctrl.active_sk);
        netstack_socket_free(tdctrl.active_sk);
        tdctrl.active_sk = NULL;
    }

    rc = VMM_OK;

fail1:
    netstack_socket_close(tdctrl.sk);
fail:
    netstack_socket_free(tdctrl.sk);

    return rc;
}

/**
 * @brief 模块初始化：准备 telnetd 控制块、收发缓冲与会话字符设备并启动主线程
 *
 * @details 流程：清零控制块 →（启用 CONFIG_TELNETD_HISTORY 时）按
 *          CONFIG_TELNETD_HISTORY_SIZE 初始化命令行历史 → 从设备树根节点下的
 *          vmminfo 节点读取 `telnetd_priority`、`telnetd_time_slice`、`telnetd_port`，
 *          缺失时分别回退为 VMM_THREAD_DEF_PRIORITY、VMM_THREAD_DEF_TIME_SLICE
 *          与端口 23 → 释放节点引用 → 初始化自旋锁并置 `disconnected = TRUE`、
 *          两个缓冲的头/尾/计数清零 → 分配 TELNETD_TX_BUFFER_SIZE 的发送缓冲与
 *          TELNETD_RX_BUFFER_SIZE 的接收缓冲 → 把会话字符设备命名为 "telnetd"
 *          并挂上 `telnetd_char_device_read()` / `telnetd_char_device_write()` →
 *          以读到的优先级和时间片创建 "telnetd" 线程并立即启动。
 *
 * @return 找不到 vmminfo 节点返回 VMM_ERR_FAIL；缓冲分配失败返回 VMM_ERR_NOMEM
 *         （接收缓冲分配失败时已先释放发送缓冲）；正常返回 VMM_OK。
 *
 * @note 有意**不**把该字符设备注册进字符设备表，使其对 hypervisor 其它部分不可见，
 *       也就无法被改设为 stdio 设备（原注释即表达此意）。
 * @note 线程创建失败不返回错误码，而是直接 `vmm_panic()`。
 */
static int __init daemon_telnetd_init(void)
{
    uint32_t                telnetd_priority;
    uint32_t                telnetd_time_slice;
    vmm_device_tree_node_t *node;

    /* Reset telnetd control information */
    memset(&tdctrl, 0, sizeof(tdctrl));

#ifdef CONFIG_TELNETD_HISTORY
    INIT_HISTORY(&tdctrl.history, CONFIG_TELNETD_HISTORY_SIZE, CONFIG_TELNETD_CMD_WIDTH);
#endif

    /* Retrive telnetd time slice */
    node = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_VMMINFO_NODE_NAME);

    if (!node) {
        return VMM_ERR_FAIL;
    }

    if (vmm_device_tree_read_u32(node, "telnetd_priority", &telnetd_priority)) {
        telnetd_priority = VMM_THREAD_DEF_PRIORITY;
    }

    if (vmm_device_tree_read_u32(node, "telnetd_time_slice", &telnetd_time_slice)) {
        telnetd_time_slice = VMM_THREAD_DEF_TIME_SLICE;
    }

    if (vmm_device_tree_read_u32(node, "telnetd_port", &tdctrl.port)) {
        tdctrl.port = 23;
    }

    vmm_device_tree_dref_node(node);

    /* Sanitize telnetd control information */
    tdctrl.sk        = NULL;
    tdctrl.active_sk = NULL;
    INIT_SPIN_LOCK(&tdctrl.lock);
    tdctrl.disconnected = TRUE;
    tdctrl.tx_buf_head = tdctrl.tx_buf_tail = tdctrl.tx_buf_count = 0;
    tdctrl.rx_buf_head = tdctrl.rx_buf_tail = tdctrl.rx_buf_count = 0;
    tdctrl.tx_buf = tdctrl.rx_buf = NULL;

    /* Allocate Tx & Rx buffers */
    tdctrl.tx_buf                 = vmm_zalloc(TELNETD_TX_BUFFER_SIZE);

    if (!tdctrl.tx_buf) {
        return VMM_ERR_NOMEM;
    }

    tdctrl.rx_buf = vmm_zalloc(TELNETD_RX_BUFFER_SIZE);

    if (!tdctrl.rx_buf) {
        vmm_free(tdctrl.tx_buf);
        return VMM_ERR_NOMEM;
    }

    /* Setup telnetd dummy character device */
    tdctrl.cdev_ingets    = FALSE;
    tdctrl.cdev_incmdexec = FALSE;
    strcpy(tdctrl.cdev.name, "telnetd");
    tdctrl.cdev.read   = telnetd_char_device_read;
    tdctrl.cdev.write  = telnetd_char_device_write;

    /* Note: We don't register telnetd dummy character device so that
     * it is not visible to other part of hypervisor. This way we can
     * also avoid someone setting telnetd dummy character device as
     * stdio device.
     */

    /* Create telnetd main thread */
    tdctrl.main_thread = vmm_threads_create("telnetd", &telnetd_main, NULL, telnetd_priority, telnetd_time_slice);

    if (!tdctrl.main_thread) {
        vmm_panic("telnetd: main thread creation failed.\n");
    }

    /* Start telnetd main thread */
    vmm_threads_start(tdctrl.main_thread);

    return VMM_OK;
}

/**
 * @brief 模块退出：停止并销毁 telnetd 主线程
 *
 * @details 依次调用 `vmm_threads_stop(tdctrl.main_thread)` 与
 *          `vmm_threads_destroy(tdctrl.main_thread)`。
 *
 * @note 未判空 `main_thread`；也未释放 `tx_buf`/`rx_buf`，未关闭 `sk`/`active_sk`，
 *       未清除会话字符设备指针——本模块实际按常驻服务对待，退出路径并不完整。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static void __exit daemon_telnetd_exit(void)
{
    /* Stop and destroy telnetd main thread */
    vmm_threads_stop(tdctrl.main_thread);
    vmm_threads_destroy(tdctrl.main_thread);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
