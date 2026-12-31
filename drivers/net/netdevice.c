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
 * @file netdevice.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @author Pranav Sawargaonkar <pranav.sawargaonkar@gmail.com>
 * @brief Network Device framework source
 */

#include <linux/netdevice.h>

/**
 * @brief 分配一个网络设备结构并设置其名称
 *
 * @details 以零初始化方式分配 @c net_device，随后用 strlcpy 拷贝名称；
 *          名称长度达到或超过 @c name 字段容量时释放内存并返回 NULL。
 *          成功后把设备状态置为 NETDEV_UNINITIALIZED。
 *
 * @param[in] name 设备名称，必须能完整放入 net_device.name
 *
 * @return 成功返回新设备指针，内存不足或名称过长时返回 NULL
 */

struct net_device *netdev_alloc(const char *name)
{
    struct net_device *ndev;

    ndev = vmm_zalloc(sizeof(struct net_device));

    if (!ndev) {
        vmm_printf("%s Failed to allocate net device\n", __func__);
        return NULL;
    }

    if (strlcpy(ndev->name, name, sizeof(ndev->name)) >= sizeof(ndev->name)) {
        vmm_free(ndev);
        return NULL;
    }

    ndev->state = NETDEV_UNINITIALIZED;

    return ndev;
}

/**
 * @brief 为网络设备创建并注册底层 vmm_netport
 *
 * @details 按设备名分配默认队列长度的 netport，填充父设备、MTU、链路变化/
 *          可接收/下行发送三个回调以及私有指针，复制 MAC 地址，随后把端口
 *          登记到网络端口框架并挂接到网桥：
 *          - 若设备带有设备树节点且存在 @c switch 属性，则按名称查找该网桥，
 *            找不到时直接 panic；
 *          - 否则挂到默认网桥，默认网桥不存在时同样 panic。
 *
 * @param[in] ndev 已分配的网络设备
 *
 * @return 成功返回 VMM_OK，netport 分配失败返回 VMM_ERR_NOMEM
 *
 * @note 设备未绑定 vmm_dev 时只注册端口而不挂接任何网桥。
 */

static int netdev_register_port(struct net_device *ndev)
{
    struct vmm_netport   *port;
    const char           *attr;
    struct vmm_netswitch *nsw;
    vmm_device_t         *dev = ndev->vmm_dev;

    port                      = vmm_netport_alloc(ndev->name, VMM_NETPORT_DEF_QUEUE_SIZE);

    if (!port) {
        vmm_printf("Failed to allocate netport for %s\n", ndev->name);
        return VMM_ERR_NOMEM;
    }

    port->dev.parent       = dev;
    port->mtu              = ndev->mtu;
    port->link_changed     = netdev_set_link;
    port->can_receive      = netdev_can_receive;
    port->switch2port_xfer = netdev_switch2port_xfer;
    port->private          = ndev;
    memcpy(port->macaddr, ndev->dev_addr, ETH_ALEN);

    ndev->nsw_private = port;

    vmm_netport_register(port);

    if (dev) {
        if (dev->of_node && vmm_device_tree_read_string(dev->of_node, "switch", &attr) == VMM_OK) {
            nsw = vmm_netswitch_find(attr);

            if (!nsw) {
                vmm_panic("%s: Cannot find netswitch \"%s\"\n", ndev->name, attr);
            }

            vmm_netswitch_port_add(nsw, port);
        } else {
            /* Add port to default switch if not specified. */
            nsw = vmm_netswitch_default();

            if (nsw) {
                vmm_netswitch_port_add(nsw, port);
            } else {
                vmm_panic(
                    "%s: Failed to find default "
                    "netswitch\n",
                    ndev->name);
            }
        }
    }

    return VMM_OK;
}

/**
 * @brief 注册网络设备：执行驱动初始化并挂接网络端口
 *
 * @details 先校验指针，再调用 netdev_ops->ndo_init（若提供），失败时打印
 *          错误并直接返回；随后清除 NETDEV_UNINITIALIZED、置位
 *          NETDEV_REGISTERED，最后调用 netdev_register_port 完成端口注册。
 *
 * @param[in] ndev 待注册的网络设备
 *
 * @return 成功返回 VMM_OK；参数为空返回 VMM_ERR_FAIL；驱动初始化或端口
 *         注册失败时返回对应错误码
 *
 * @note 属代码现状，本批仅登记不改：NETDEV_REGISTERED 在端口注册之前置位，
 *       端口注册失败时不会回滚该状态。
 */

int register_netdev(struct net_device *ndev)
{
    int rc = VMM_OK;

    if (ndev == NULL) {
        return VMM_ERR_FAIL;
    }

    if (ndev->netdev_ops && ndev->netdev_ops->ndo_init) {
        rc = ndev->netdev_ops->ndo_init(ndev);

        if (rc != VMM_OK) {
            vmm_printf(
                "%s: Device %s Failed during initializaion"
                "with err %d!!!!\n",
                __func__, ndev->name, rc);
            goto fail_ndev_reg;
        }
    }

    ndev->state &= ~NETDEV_UNINITIALIZED;
    ndev->state |= NETDEV_REGISTERED;

    rc = netdev_register_port(ndev);

    return rc;

fail_ndev_reg:
    return rc;
}

/**
 * @brief 注销网络设备
 *
 * @details 仅清除 NETDEV_REGISTERED 与 NETDEV_TX_ALLOWED 两个状态位，
 *          不调用驱动的 ndo_stop，也不释放此前注册的 netport。
 *
 * @param[in] ndev 待注销的网络设备
 *
 * @return 参数为空返回 VMM_ERR_FAIL，否则恒返回 VMM_OK
 *
 * @note 属代码现状，本批仅登记不改：本函数未真正释放 netport 等资源，
 *       与 register_netdev 的注册动作不对称。
 */

int netdev_unregister(struct net_device *ndev)
{
    int rc = VMM_OK;

    if (ndev == NULL) {
        return VMM_ERR_FAIL;
    }

    ndev->state &= ~(NETDEV_REGISTERED | NETDEV_TX_ALLOWED);

    return rc;
}

/**
 * @brief 网络端口链路状态变化回调，联动打开或关闭网络设备
 *
 * @details 端口带有 VMM_NETPORT_LINK_UP 标志时调用驱动的 ndo_open，
 *          返回 0 则置位 NETDEV_OPEN，否则清除该位；链路断开时调用
 *          ndo_stop 并清除 NETDEV_OPEN。
 *
 * @param[in] port 发生链路变化的网络端口，其 private 字段指向网络设备
 */

void netdev_set_link(struct vmm_netport *port)
{
    struct net_device *dev = (struct net_device *)port->private;

    if (port->flags & VMM_NETPORT_LINK_UP) {
        if (!dev->netdev_ops->ndo_open(dev)) {
            dev->state |= NETDEV_OPEN;
        } else {
            dev->state &= ~NETDEV_OPEN;
        }
    } else {
        dev->netdev_ops->ndo_stop(dev);
        dev->state &= ~NETDEV_OPEN;
    }
}

/**
 * @brief 判断网络端口当前是否还能接收报文
 *
 * @details 以网络设备的发送队列是否已停止作为背压依据：队列停止时返回 0，
 *          提示上层暂停投递，否则返回 1。
 *
 * @param[in] port 目标网络端口，其 private 字段指向网络设备
 *
 * @return 可继续接收返回 1，发送队列已停止返回 0
 */

int netdev_can_receive(struct vmm_netport *port)
{
    struct net_device *dev = (struct net_device *)port->private;

    if (netif_queue_stopped(dev)) {
        return 0;
    }

    return 1;
}

/**
 * @brief 网桥到网络端口的下行发送回调
 *
 * @details 若 mbuf 为分片链（m_next 非空），先按设备 MTU 与报文长度取较小值
 *          把数据线性拷贝到新缓冲区，释放原 mbuf 并用 MEXTADD 重新挂载一段
 *          外部缓冲，从而避免驱动处理分片；随后调用 ndo_start_xmit 交给
 *          具体网卡发送。
 *
 * @param[in] port 目标网络端口，其 private 字段指向网络设备
 * @param[in] mbuf 待发送的报文缓冲
 *
 * @return 恒返回 VMM_OK
 *
 * @note 属代码现状，本批仅登记不改：线性化时未校验 vmm_malloc 的返回值，
 *       分配失败会把空指针传给 m_copydata。
 */

int netdev_switch2port_xfer(struct vmm_netport *port, struct vmm_mbuf *mbuf)
{
    int                rc  = VMM_OK;
    struct net_device *dev = (struct net_device *)port->private;
    char              *buf;
    int                len;

    if (mbuf->m_next) {
        /* Cannot avoid a copy in case of fragmented mbuf data */
        len = min(dev->mtu, (uint32_t)mbuf->m_pktlen);
        buf = vmm_malloc(len);
        m_copydata(mbuf, 0, len, buf);
        m_freem(mbuf);
        MGETHDR(mbuf, 0, 0);
        MEXTADD(mbuf, buf, len, 0, 0);
    }

    dev->netdev_ops->ndo_start_xmit(mbuf, dev);

    return rc;
}

/**
 * @brief 分配以太网设备及其私有数据区
 *
 * @details 分配并清零 @c net_device，再分配 @p sizeof_private 字节的私有区；
 *          任一步失败都会释放已分配内存并返回 NULL。成功后状态置为
 *          NETDEV_UNINITIALIZED，设备名留待调用者填写。
 *
 * @param[in] sizeof_private 驱动私有数据区大小（字节）
 *
 * @return 成功返回新设备指针，内存不足时返回 NULL
 */

struct net_device *alloc_etherdev(int sizeof_private)
{
    struct net_device *ndev;

    ndev = vmm_zalloc(sizeof(struct net_device));

    if (!ndev) {
        vmm_printf("%s Failed to allocate net device\n", __func__);
        return NULL;
    }

    ndev->private = (void *)vmm_zalloc(sizeof_private);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!ndev->private) {
        vmm_printf("%s Failed to allocate ndev->private of size %d\n", __func__, sizeof_private);
        vmm_free(ndev);
        return NULL;
    }

    ndev->state = NETDEV_UNINITIALIZED;

    return ndev;
}
