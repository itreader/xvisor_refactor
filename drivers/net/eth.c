/**
 * @file drivers/net/eth.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2015 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Adapted from Linux kernel version 3.18 net/core/dev.c file
 * by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 *
 * INET     An implementation of the TCP/IP protocol suite for the LINUX
 *      operating system.  INET is implemented using the  BSD Socket
 *      interface as the means of communication with the user level.
 *
 *      Ethernet-type device handling.
 *
 * Version: @(#)eth.c   1.0.7   05/25/93
 *
 * Authors: Ross Biro
 *      Fred N. van Kempen, <waltje@uWalt.NL.Mugnet.ORG>
 *      Mark Evans, <evansmp@uhura.aston.ac.uk>
 *      Florian  La Roche, <rzsfl@rz.uni-sb.de>
 *      Alan Cox, <gw4pts@gw4pts.ampr.org>
 *
 * Fixes:
 *      Mr Linux    : Arp problems
 *      Alan Cox    : Generic queue tidyup (very tiny here)
 *      Alan Cox    : eth_header ntohs should be htons
 *      Alan Cox    : eth_rebuild_header missing an htons and
 *                minor other things.
 *      Tegge       : Arp bug fixes.
 *      Florian     : Removed many unnecessary functions, code cleanup
 *                and changes for new arp and skbuff.
 *      Alan Cox    : Redid header building to reflect new format.
 *      Alan Cox    : ARP only when compiled with CONFIG_INET
 *      Greg Page   : 802.2 and SNAP stuff.
 *      Alan Cox    : MAC layer pointers/new format.
 *      Paul Gortmaker  : eth_copy_and_sum shouldn't csum padding.
 *      Alan Cox    : Protect against forwarding explosions with
 *                older network drivers and IFF_ALLMULTI.
 *  Christer Weinigel   : Better rebuild header message.
 *             Andrew Morton    : 26Feb01: kill ether_setup() - use netdev_boot_setup().
 *
 *      This program is free software; you can redistribute it and/or
 *      modify it under the terms of the GNU General Public License
 *      as published by the Free Software Foundation; either version
 *      2 of the License, or (at your option) any later version.
 *
 * @file eth.c
 * @author Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * @brief Ethernet-type device handling.
 */

#include <linux/etherdevice.h>
#include <linux/netdevice.h>

/**
 * @brief 分配并初始化一个以太网设备，附带指定大小的私有数据区
 *
 * @details 当 @p txqs 与 @p rxqs 均不等于 1 时，提示本移植尚不支持多队列；
 *          随后调用 alloc_etherdev 分配设备与私有区，分配失败返回 NULL，
 *          成功则执行 ether_setup 填充以太网通用字段，并按 @c eth%d 规则
 *          以静态计数器递增命名。
 *
 * @param[in] sizeof_private 驱动私有数据区大小（字节）
 * @param[in] txqs 发送队列数量，当前仅支持 1
 * @param[in] rxqs 接收队列数量，当前仅支持 1
 *
 * @return 成功返回已初始化的网络设备指针，内存不足时返回 NULL
 *
 * @note 属代码现状，本批仅登记不改：多队列判定使用与逻辑，
 *       仅当两个队列数都不为 1 时才告警。
 */

struct net_device *alloc_etherdev_mqs(int sizeof_private, uint32_t txqs, uint32_t rxqs)
{
    static int         eth_num = 0;
    struct net_device *ndev    = NULL;

    if (1 != txqs && 1 != rxqs) {
        vmm_lwarning(NULL, "Multi-queue network is not supported yet.");
    }

    ndev = alloc_etherdev(sizeof_private);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!ndev) {
        return NULL;
    }

    ether_setup(ndev);
    snprintf(ndev->name, sizeof(ndev->name), "eth%d", eth_num++);

    return ndev;
}

EXPORT_SYMBOL(alloc_etherdev_mqs);
