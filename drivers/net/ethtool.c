/**
 * @file drivers/net/ethtool.c
 * @brief 中文简要说明
 */
/*
 * net/core/ethtool.c - Ethtool ioctl handler
 * Copyright (c) 2003 Matthew Wilcox <matthew@wil.cx>
 *
 * This file is where we call all the ethtool_ops commands to get
 * the information ethtool needs.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <linux/errno.h>
#include <linux/ethtool.h>
#include <linux/module.h>
#include <linux/netdevice.h>
#include <linux/types.h>

/**
 * @brief 获取设备链路状态的通用占位实现
 *
 * @details 本移植版本不查询实际的载波状态，固定返回 0；保留该 ops 入口以便驱动注册。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @return 恒返回 0
 */

uint32_t ethtool_op_get_link(struct net_device *dev)
{
    return 0;
}

/**
 * @brief 获取接收校验和卸载状态的通用占位实现
 *
 * @details 不读取硬件能力，固定返回 0，表示未启用接收校验和卸载。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @return 恒返回 0
 */

uint32_t ethtool_op_get_rx_csum(struct net_device *dev)
{
    return 0;
}

EXPORT_SYMBOL(ethtool_op_get_rx_csum);

/**
 * @brief 获取发送校验和卸载状态的通用占位实现
 *
 * @details 不读取硬件能力，固定返回 0，表示未启用发送校验和卸载。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @return 恒返回 0
 */

uint32_t ethtool_op_get_tx_csum(struct net_device *dev)
{
    return 0;
}

EXPORT_SYMBOL(ethtool_op_get_tx_csum);

/**
 * @brief 设置发送校验和卸载的通用占位实现
 *
 * @details 忽略请求值 @p data，不操作硬件，固定返回成功。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @param[in] data 请求的校验和设置（未使用）
 *
 * @return 恒返回 0（成功）
 */

int ethtool_op_set_tx_csum(struct net_device *dev, uint32_t data)
{
    return 0;
}

/**
 * @brief 设置硬件发送校验和卸载的通用占位实现
 *
 * @details 忽略请求值 @p data，不操作硬件，固定返回成功。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @param[in] data 请求的校验和设置（未使用）
 *
 * @return 恒返回 0（成功）
 */

int ethtool_op_set_tx_hw_csum(struct net_device *dev, uint32_t data)
{
    return 0;
}

/**
 * @brief 设置 IPv6 发送校验和卸载的通用占位实现
 *
 * @details 忽略请求值 @p data，不操作硬件，固定返回成功。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @param[in] data 请求的校验和设置（未使用）
 *
 * @return 恒返回 0（成功）
 */

int ethtool_op_set_tx_ipv6_csum(struct net_device *dev, uint32_t data)
{
    return 0;
}

/**
 * @brief 获取散列/聚集（SG）能力的通用占位实现
 *
 * @details 固定返回 0，表示未声明支持 scatter-gather。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @return 恒返回 0
 */

uint32_t ethtool_op_get_sg(struct net_device *dev)
{
    return 0;
}

/**
 * @brief 设置散列/聚集（SG）能力的通用占位实现
 *
 * @details 忽略请求值 @p data，不操作硬件，固定返回成功。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @param[in] data 请求的 SG 设置（未使用）
 *
 * @return 恒返回 0（成功）
 */

int ethtool_op_set_sg(struct net_device *dev, uint32_t data)
{
    return 0;
}

/**
 * @brief 获取 TCP 分段卸载（TSO）能力的通用占位实现
 *
 * @details 固定返回 0，表示未声明支持 TSO。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @return 恒返回 0
 */

uint32_t ethtool_op_get_tso(struct net_device *dev)
{
    return 0;
}

/**
 * @brief 设置 TCP 分段卸载（TSO）能力的通用占位实现
 *
 * @details 忽略请求值 @p data，不操作硬件，固定返回成功。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @param[in] data 请求的 TSO 设置（未使用）
 *
 * @return 恒返回 0（成功）
 */

int ethtool_op_set_tso(struct net_device *dev, uint32_t data)
{
    return 0;
}

/**
 * @brief 获取 UDP 分片卸载（UFO）能力的通用占位实现
 *
 * @details 固定返回 0，表示未声明支持 UFO。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @return 恒返回 0
 */

uint32_t ethtool_op_get_ufo(struct net_device *dev)
{
    return 0;
}

/**
 * @brief 设置 UDP 分片卸载（UFO）能力的通用占位实现
 *
 * @details 忽略请求值 @p data，不操作硬件，固定返回成功。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @param[in] data 请求的 UFO 设置（未使用）
 *
 * @return 恒返回 0（成功）
 */

int ethtool_op_set_ufo(struct net_device *dev, uint32_t data)
{
    return 0;
}

/**
 * @brief 获取设备私有标志的通用占位实现
 *
 * @details 固定返回 0，不反映任何驱动私有标志。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @return 恒返回 0
 */

uint32_t ethtool_op_get_flags(struct net_device *dev)
{
    return 0;
}

/**
 * @brief 设置设备私有标志的通用占位实现
 *
 * @details 忽略请求值 @p data，不修改任何状态，固定返回成功。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @param[in] data 请求的标志值（未使用）
 *
 * @return 恒返回 0（成功）
 */

int ethtool_op_set_flags(struct net_device *dev, uint32_t data)
{
    return 0;
}

#if 0
/**
 * @brief ethtool ioctl 的入口占位实现（未编译）
 *
 * @details 该函数整体位于 @c \#if 0 中，当前不参与编译；若启用也仅返回成功，
 *          不解析请求、不调用任何 ethtool_ops。
 *
 * @param[in] net 所属网络命名空间（未使用）
 * @param[in] ifr ioctl 请求结构（未使用）
 *
 * @return 恒返回 0
 */

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
int dev_ethtool(struct net *net, struct ifreq *ifr)
{
    return 0;
}
#endif
