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
 * @file vsdaemon_telnet.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief vserial 守护进程 telnet 传输实现
 */

#include <libs/netstack.h>
#include <libs/stringlib.h>
#include <libs/vsdaemon.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_macros.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>

#define MODULE_DESC             "vsdaemon telnet transport"
#define MODULE_AUTHOR           "Anup Patel"
#define MODULE_LICENSE          "GPL"
#define MODULE_IPRIORITY        (VSDAEMON_IPRIORITY + NETSTACK_IPRIORITY + 1)
#define MODULE_INIT             vsdaemon_telnet_init
#define MODULE_EXIT             vsdaemon_telnet_exit

#define VSDAEMON_TXBUF_SIZE     4096
#define VSDAEMON_RXTIMEOUT_MS   400

#define VSDAEMON_MAX_FLUSH_SIZE 128

struct vsdaemon_telnet {
    /* tcp port number */
    uint32_t port;

    /* socket pointers */
    struct netstack_socket *sk;

    /* active connection */
    struct netstack_socket *active_sk;

    /* tx buffer */
    uint8_t        tx_buf[VSDAEMON_TXBUF_SIZE];
    uint32_t       tx_buf_head;
    uint32_t       tx_buf_tail;
    uint32_t       tx_buf_count;
    vmm_spinlock_t tx_buf_lock;
};

/**
 * @brief 校验 TCP 端口号是否可用
 *
 * @details 拒绝 1024 以下的知名端口以及大于 65535 的端口。
 *
 * @param[in] port 待校验的端口号
 *
 * @return 端口合法返回 TRUE，否则返回 FALSE
 */

static bool vsdaemon_valid_port(uint32_t port)
{
    if (port < 1024) {
        /* Well-known port number not allowed */
        return FALSE;
    }

    if (65535 < port) {
        /* Maximum port number is 65535 */
        return FALSE;
    }

    return TRUE;
}

/**
 * @brief 把发送缓冲区中的数据冲刷到当前 TCP 连接
 *
 * @details 在自旋锁保护下每次最多取出 128 字节，解锁后通过活动套接字
 *          发送；循环直到缓冲区为空、没有活动连接或发送失败。
 *
 * @param[in] tnet telnet 传输私有数据
 */

static void vsdaemon_flush_tx_buffer(struct vsdaemon_telnet *tnet)
{
    int         rc;
    uint32_t    tx_count;
    irq_flags_t flags;
    uint8_t     tx_buf[VSDAEMON_MAX_FLUSH_SIZE];

    for (;;) {
        /* Lock connection state */
        vmm_spin_lock_irq_save(&tnet->tx_buf_lock, flags);

        /* Get data from Tx buffer */
        tx_count = 0;

        while (tnet->tx_buf_count && (tx_count < VSDAEMON_MAX_FLUSH_SIZE)) {
            tx_buf[tx_count] = tnet->tx_buf[tnet->tx_buf_head];
            tnet->tx_buf_head++;

            if (tnet->tx_buf_head >= VSDAEMON_TXBUF_SIZE) {
                tnet->tx_buf_head = 0;
            }

            tnet->tx_buf_count--;
            tx_count++;
        }

        /* Unlock connection state */
        vmm_spin_unlock_irq_restore(&tnet->tx_buf_lock, flags);

        /* Transmit the pending Tx data */
        if (tx_count && tnet->active_sk) {
            rc = netstack_socket_write(tnet->active_sk, &tx_buf[0], tx_count);

            if (rc) {
                return;
            }
        } else {
            return;
        }
    }
}

/**
 * @brief telnet 传输的字符接收回调
 *
 * @details 把字符追加到发送环形缓冲区；缓冲区已满时先丢弃最旧的字符再
 *          追加。使用自旋锁保护，可在中断上下文调用。
 *
 * @param[in] vsd vsdaemon 实例
 * @param[in] ch 收到的字符
 */

static void vsdaemon_telnet_receive_char(struct vsdaemon *vsd, uint8_t ch)
{
    irq_flags_t             flags;
    struct vsdaemon_telnet *tnet = vsdaemon_transport_get_data(vsd);

    vmm_spin_lock_irq_save(&tnet->tx_buf_lock, flags);

    if (VSDAEMON_TXBUF_SIZE == tnet->tx_buf_count) {
        tnet->tx_buf_head++;

        if (tnet->tx_buf_head >= VSDAEMON_TXBUF_SIZE) {
            tnet->tx_buf_head = 0;
        }

        tnet->tx_buf_count--;
    }

    tnet->tx_buf[tnet->tx_buf_tail] = ch;

    tnet->tx_buf_tail++;

    if (tnet->tx_buf_tail >= VSDAEMON_TXBUF_SIZE) {
        tnet->tx_buf_tail = 0;
    }

    tnet->tx_buf_count++;

    vmm_spin_unlock_irq_restore(&tnet->tx_buf_lock, flags);
}

/**
 * @brief telnet 传输的主循环
 *
 * @details 循环接受 TCP 连接；连接建立后先冲刷发送缓冲区，再以 400ms
 *          超时接收数据，超时继续等待、其他错误则断开连接，收到的数据
 *          逐块送入虚拟串口。连接释放后继续接受新连接。
 *
 * @param[in] vsd vsdaemon 实例
 *
 * @return 接受连接失败时返回该错误码；循环正常不会退出
 *
 * @note vmm_vserial_send() 的返回值被忽略，虚拟串口缓冲区满时部分数据会
 *       被静默丢弃。属代码现状，本批仅登记不改。
 */

static int vsdaemon_telnet_main_loop(struct vsdaemon *vsd)
{
    int                        rc;
    struct netstack_socket_buf buf;
    struct vsdaemon_telnet    *tnet = vsdaemon_transport_get_data(vsd);

    for (;;) {
        rc = netstack_socket_accept(tnet->sk, &tnet->active_sk);

        if (rc) {
            return rc;
        }

        while (1) {
            vsdaemon_flush_tx_buffer(tnet);

            rc = netstack_socket_recv(tnet->active_sk, &buf, VSDAEMON_RXTIMEOUT_MS);

            if (rc == VMM_ERR_TIMEDOUT) {
                continue;
            } else if (rc) {
                break;
            }

            do {
                vmm_vserial_send(vsd->vser, (uint8_t *)buf.data, buf.len);
            } while (!(rc = netstack_socket_nextbuf(&buf)));

            netstack_socket_freebuf(&buf);
        }

        netstack_socket_close(tnet->active_sk);
        netstack_socket_free(tnet->active_sk);
        tnet->active_sk = NULL;
    }

    return VMM_OK;
}

/**
 * @brief 初始化 telnet 传输
 *
 * @details 解析并校验端口号（argv[0]），分配传输私有数据与 TCP 套接字，
 *          绑定到所有地址的指定端口并进入监听，初始化发送环形缓冲区与
 *          自旋锁。
 *
 * @param[in] vsd vsdaemon 实例
 * @param[in] argc 参数个数，至少为 1
 * @param[in] argv 参数数组，argv[0] 为端口号字符串
 *
 * @return VMM_OK 表示成功；参数不足或端口非法返回 VMM_ERR_INVALID；
 *         内存不足返回 VMM_ERR_NOMEM；其余为套接字绑定或监听错误码
 */

static int vsdaemon_telnet_setup(struct vsdaemon *vsd, int argc, char **argv)
{
    int                     rc = VMM_OK;
    uint32_t                port;
    struct vsdaemon_telnet *tnet;

    if (argc < 1) {
        return VMM_ERR_INVALID;
    }

    port = strtoul(argv[0], NULL, 0);

    if (!vsdaemon_valid_port(port)) {
        return VMM_ERR_INVALID;
    }

    tnet = vmm_zalloc(sizeof(*tnet));

    if (!tnet) {
        return VMM_ERR_NOMEM;
    }

    tnet->port = port;

    tnet->sk   = netstack_socket_alloc(NETSTACK_SOCKET_TCP);

    if (!tnet->sk) {
        rc = VMM_ERR_NOMEM;
        goto fail1;
    }

    rc = netstack_socket_bind(tnet->sk, NULL, tnet->port);

    if (rc) {
        goto fail2;
    }

    rc = netstack_socket_listen(tnet->sk);

    if (rc) {
        goto fail3;
    }

    tnet->active_sk   = NULL;

    tnet->tx_buf_head = tnet->tx_buf_tail = tnet->tx_buf_count = 0;
    INIT_SPIN_LOCK(&tnet->tx_buf_lock);

    vsdaemon_transport_set_data(vsd, tnet);

    return VMM_OK;

fail3:
    netstack_socket_close(tnet->sk);
fail2:
    netstack_socket_free(tnet->sk);
fail1:
    vmm_free(tnet);
    return rc;
}

/**
 * @brief 释放 telnet 传输资源
 *
 * @details 清空传输私有数据，关闭并释放活动连接与监听套接字，最后释放
 *          私有数据内存。
 *
 * @param[in] vsd vsdaemon 实例
 */

static void vsdaemon_telnet_cleanup(struct vsdaemon *vsd)
{
    struct vsdaemon_telnet *tnet = vsdaemon_transport_get_data(vsd);

    vsdaemon_transport_set_data(vsd, NULL);

    if (tnet->active_sk) {
        netstack_socket_close(tnet->active_sk);
        netstack_socket_free(tnet->active_sk);
    }

    netstack_socket_disconnect(tnet->sk);

    netstack_socket_close(tnet->sk);
    netstack_socket_free(tnet->sk);

    vmm_free(tnet);
}

static struct vsdaemon_transport telnet = {
    .name         = "telnet",
    .setup        = vsdaemon_telnet_setup,
    .cleanup      = vsdaemon_telnet_cleanup,
    .main_loop    = vsdaemon_telnet_main_loop,
    .receive_char = vsdaemon_telnet_receive_char,
};

/**
 * @brief telnet 传输模块初始化
 *
 * @return 注册 telnet 传输实现的返回值
 */

static int __init vsdaemon_telnet_init(void)
{
    return vsdaemon_transport_register(&telnet);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit vsdaemon_telnet_exit(void)
{
    vsdaemon_transport_unregister(&telnet);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
