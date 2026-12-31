/**
 * Copyright (C) 2015 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Adapted from Linux kernel version 3.18 net/core/dev.c file
 * by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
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
 * @file dev.c
 * @author Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * @brief NET3 Protocol independent device support routines.
 */

#include <linux/netdevice.h>
#include <linux/phy.h>

int netdev_budget __read_mostly = 300;

/**
 * @brief NAPI 轮询转接回调，把网络端口惰性传输事件转为一次 NAPI poll 调用
 *
 * @details 该函数作为 netport 惰性传输（lazy xfer）的回调注册，参数 @p arg 即
 *          对应的 @c napi_struct。收到调度后直接以给定预算调用 napi->poll，
 *          由具体网卡驱动完成收包处理；@p port 本身未使用。
 *
 * @param[in] port 触发本次调用的网络端口（未使用）
 * @param[in] arg 指向 @c napi_struct 的指针，由 INIT_NETPORT_LAZY 注册时传入
 * @param[in] budget 本次轮询允许处理的最大报文数
 */

static void lazy_xfer2napi_poll(struct vmm_netport *port, void *arg, int budget)
{
    struct napi_struct *napi = arg;

    napi->poll(napi, budget);
}

/**
 * @brief 为一个网络设备初始化 NAPI 实例
 *
 * @details 记录所属设备与轮询函数，并以设备的私有网络端口
 *          （dev->nsw_private）为对象初始化惰性传输结构 @c napi->lazy，
 *          预算取全局 netdev_budget，回调为 lazy_xfer2napi_poll。
 *          若 @p weight 超过 NAPI_POLL_WEIGHT 仅打印一次告警，不做裁剪。
 *
 * @param[in] dev 网络设备
 * @param[in] napi 待初始化的 NAPI 实例
 * @param[in] poll 驱动的轮询函数
 * @param[in] weight 轮询权重，建议不超过 NAPI_POLL_WEIGHT
 *
 * @note 属代码现状，本批仅登记不改：本实现未校验 dev->nsw_private 是否为空，
 *       若设备尚未绑定网络端口，后续 napi_schedule 才会发现端口无效。
 */

void netif_napi_add(struct net_device *dev, struct napi_struct *napi, int (*poll)(struct napi_struct *, int), int weight)
{
    struct vmm_netport *port = dev->nsw_private;

    if (weight > NAPI_POLL_WEIGHT) {
        pr_err_once(
            "netif_napi_add() called with weight %d on "
            "device %s\n",
            weight, dev->name);
    }

    napi->dev  = dev;
    napi->poll = poll;
    INIT_NETPORT_LAZY(&napi->lazy, port, netdev_budget, NULL, lazy_xfer2napi_poll);
}

EXPORT_SYMBOL(netif_napi_add);

/**
 * @brief 禁用 NAPI 实例（本移植版本为空实现）
 *
 * @details 原 Linux 实现中的状态位操作与睡眠等待均被 @c \#if 0 屏蔽，
 *          函数保留仅为维持驱动代码的调用接口兼容。
 *
 * @param[in] n 目标 NAPI 实例（未使用）
 */

void napi_disable(struct napi_struct *n)
{
#if 0
    might_sleep();
    set_bit(NAPI_STATE_DISABLE, &n->state);

    while (test_and_set_bit(NAPI_STATE_SCHED, &n->state))
        msleep(1);

    clear_bit(NAPI_STATE_DISABLE, &n->state);
#endif
}

/**
 * @brief 重新启用 NAPI 实例（本移植版本为空实现）
 *
 * @details 原实现中的状态断言与调度位清除均被 @c \#if 0 屏蔽，
 *          保留空函数以兼容驱动侧的 enable/disable 调用配对。
 *
 * @param[in] n 目标 NAPI 实例（未使用）
 */

void napi_enable(struct napi_struct *n)
{
#if 0
    BUG_ON(!test_bit(NAPI_STATE_SCHED, &n->state));
    smp_mb__before_clear_bit();
    clear_bit(NAPI_STATE_SCHED, &n->state);
#endif
}

/**
 * @brief 请求调度一次 NAPI 轮询
 *
 * @details 从设备私有数据取出网络端口并校验其交换机绑定；端口或交换机
 *          无效时打印错误并直接返回，否则把 @c n->lazy 挂入惰性传输队列，
 *          由交换机侧稍后回调 poll 完成实际收包。
 *
 * @param[in] n 需要调度的 NAPI 实例
 *
 * @note 属代码现状，本批仅登记不改：取 @c n->dev->nsw_private 前未判断
 *       @c n->dev 是否为空。
 */

void napi_schedule(struct napi_struct *n)
{
    struct vmm_netport *port = n->dev->nsw_private;

    if (!port || !port->nsw) {
        vmm_printf("%s: Invalid netport for %s Netdev\n", __func__, n->dev->name);
        return;
    }

    vmm_port2switch_xfer_lazy(&n->lazy);
}

/**
 * @brief 删除 NAPI 实例
 *
 * @details 本移植版本仅把惰性传输的调度计数清零，以阻止已排队的
 *          轮询继续被触发，并不释放任何内存。
 *
 * @param[in] napi 待删除的 NAPI 实例
 */

void netif_napi_del(struct napi_struct *napi)
{
    arch_atomic_write(&napi->lazy.sched_count, 0);
}

EXPORT_SYMBOL(netif_napi_del);

/**
 * @brief 完成一次 NAPI 轮询的内部实现（本移植版本为空）
 *
 * @details 原实现中的状态断言、链表摘除与调度位清除均被 @c \#if 0 屏蔽，
 *          因此本函数不做任何实际工作。
 *
 * @param[in] n 目标 NAPI 实例（未使用）
 */

void __napi_complete(struct napi_struct *n)
{
#if 0
    BUG_ON(!test_bit(NAPI_STATE_SCHED, &n->state));
    BUG_ON(n->gro_list);

    list_del(&n->poll_list);
    smp_mb__before_clear_bit();
    clear_bit(NAPI_STATE_SCHED, &n->state);
#endif
}

EXPORT_SYMBOL(__napi_complete);

/**
 * @brief 结束本次 NAPI 轮询
 *
 * @details 原实现包含 GRO 刷新与关中断下的状态清理，在本移植版本中
 *          全部被 @c \#if 0 屏蔽，函数体为空；调度计数的清零由驱动侧
 *          调用 netif_napi_del 或惰性传输机制自行完成。
 *
 * @param[in] n 目标 NAPI 实例（未使用）
 */

void napi_complete(struct napi_struct *n)
{
#if 0
    uint64_t flags;

    /*
     * don't let napi dequeue from the cpu poll list
     * just in case its running on a different cpu
     */
    if (unlikely(test_bit(NAPI_STATE_NPSVC, &n->state)))
        return;

    napi_gro_flush(n, false);
    local_irq_save(flags);
    __napi_complete(n);
    local_irq_restore(flags);
#endif
}

EXPORT_SYMBOL(napi_complete);

/**
 * @brief 在关中断上下文中调度 NAPI（本移植版本为空实现）
 *
 * @details 原实现把实例加入每 CPU 的 softnet_data 轮询链表，这里整段
 *          被 @c \#if 0 屏蔽；实际调度请使用 napi_schedule。
 *
 * @param[in] n 需要调度的 NAPI 实例（未使用）
 */
void __napi_schedule(struct napi_struct *n)
{
#if 0
    uint64_t flags;

    local_irq_save(flags);
    ____napi_schedule(&__get_cpu_var(softnet_data), n);
    local_irq_restore(flags);
#endif
}

EXPORT_SYMBOL(__napi_schedule);
