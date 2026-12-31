/**
 * Copyright (c) 2014 Anup Patel.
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
 * @file vmm_hub.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 软件Hub网络交换机实现
 */

#include <net/vmm_mbuf.h>
#include <net/vmm_netport.h>
#include <net/vmm_netswitch.h>
#include <vmm_error.h>
#include <vmm_stdio.h>

#undef DEBUG_HUB

#ifdef DEBUG_HUB
#define DPRINTF(fmt, ...)                                                                                                                            \
    do {                                                                                                                                             \
        vmm_printf(fmt, ##__VA_ARGS__);                                                                                                              \
    } while (0)
#else
#define DPRINTF(fmt, ...)                                                                                                                            \
    do {                                                                                                                                             \
    } while (0)
#endif

/**
 * @brief Hub 接收处理：把数据包广播到除源端口外的所有端口
 *
 * @param nsw 网络交换机
 * @param src 源端口
 * @param mbuf 数据包
 * @return VMM_OK 表示成功，否则返回错误码
 */
static int hub_rx_handler(struct vmm_netswitch *nsw, struct vmm_netport *src, struct vmm_mbuf *mbuf)
{
    irq_flags_t         f;
    double_list_t      *l;
    double_list_t      *l1;
    struct vmm_netport *port;

    /* Broadcast mbuf to all ports except source port */
    DPRINTF("%s: broadcasting\n", __func__);
    vmm_read_lock_irq_save_lite(&nsw->port_list_lock, f);
    list_for_each_safe(l, l1, &nsw->port_list)
    {
        port = list_port(l);

        if (port == src) {
            continue;
        }

        vmm_read_unlock_irq_restore_lite(&nsw->port_list_lock, f);
        vmm_switch2port_xfer_mbuf(nsw, port, mbuf);
        vmm_read_lock_irq_save_lite(&nsw->port_list_lock, f);
    }
    vmm_read_unlock_irq_restore_lite(&nsw->port_list_lock, f);

    return VMM_OK;
}

/**
 * @brief Hub 端口添加回调（当前无额外操作）
 *
 * @param nsw 网络交换机
 * @param port 端口
 * @return 始终返回 VMM_OK
 */
static int hub_port_add(struct vmm_netswitch *nsw, struct vmm_netport *port)
{
    /* For now nothing to do here. */
    return VMM_OK;
}

/**
 * @brief Hub 端口移除回调（当前无额外操作）
 *
 * @param nsw 网络交换机
 * @param port 端口
 * @return 始终返回 VMM_OK
 */
static int hub_port_remove(struct vmm_netswitch *nsw, struct vmm_netport *port)
{
    /* For now nothing to do here. */
    return VMM_OK;
}

/**
 * @brief 创建 Hub 网络交换机实例
 *
 * @param policy 网络交换机策略
 * @param name 实例名称
 * @param argc 参数个数
 * @param argv 参数数组
 * @return 交换机指针，失败返回 NULL
 */
static struct vmm_netswitch *hub_create(struct vmm_netswitch_policy *policy, const char *name, int argc, char **argv)
{
    int                   rc;
    struct vmm_netswitch *nsw = NULL;

    nsw                       = vmm_netswitch_alloc(policy, name);

    if (!nsw) {
        goto hub_netswitch_alloc_failed;
    }

    nsw->port2switch_xfer = hub_rx_handler;
    nsw->port_add         = hub_port_add;
    nsw->port_remove      = hub_port_remove;

    rc                    = vmm_netswitch_register(nsw, NULL, NULL);

    if (rc != 0) {
        goto hub_netswitch_register_fail;
    }

    return nsw;

hub_netswitch_register_fail:
    vmm_netswitch_free(nsw);
hub_netswitch_alloc_failed:
    return NULL;
}

/**
 * @brief 销毁 Hub 网络交换机实例
 *
 * @param policy 网络交换机策略
 * @param nsw 网络交换机
 */
static void hub_destroy(struct vmm_netswitch_policy *policy, struct vmm_netswitch *nsw)
{
    vmm_netswitch_unregister(nsw);

    vmm_netswitch_free(nsw);
}

static struct vmm_netswitch_policy hub = {
    .name    = "hub",
    .create  = hub_create,
    .destroy = hub_destroy,
};

/**
 * @brief 注册 Hub 网络交换机策略
 *
 * @return VMM_OK 表示成功，否则返回错误码
 */
int __init vmm_hub_init(void)
{
    return vmm_netswitch_policy_register(&hub);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










void __exit vmm_hub_exit(void)
{
    vmm_netswitch_policy_unregister(&hub);
}
