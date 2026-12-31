/**
 * Copyright (c) 2012 Sukanto Ghosh.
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
 * @file vmm_net.h
 * @author Sukanto Ghosh <sukantoghosh@gmail.com>
 * @brief 网络框架初始化接口
 *
 * @details 声明 mbuf 内存池、网络交换机、网络端口以及 hub/bridge 策略的
 *          初始化与退出函数，由网络框架模块按依赖顺序统一调用。
 */
#ifndef __VMM_NET_H_
#define __VMM_NET_H_

#include <vmm_types.h>

/** @brief 网络框架模块初始化优先级 */
#define VMM_NET_CLASS_IPRIORITY 1

/**
 * @brief 初始化 mbuf 内存池
 *
 * 创建 mbuf 对象池以及各级外部数据 slab 池。
 *
 * @return 成功返回 VMM_OK；mbuf 池创建失败返回 VMM_ERR_NOMEM
 */
extern int  vmm_mbufpool_init(void);
/**
 * @brief 销毁 mbuf 内存池
 *
 * 销毁 mbuf 对象池和所有已创建的外部数据 slab 池。
 */
extern void vmm_mbufpool_exit(void);

/**
 * @brief 初始化网络交换机框架
 *
 * 注册 "netswitch" 设备类，并为每个在线 CPU 创建数据包转发下半部线程。
 *
 * @return 成功返回 VMM_OK；设备类注册失败时返回其错误码
 */
extern int  vmm_netswitch_init(void);
/**
 * @brief 退出网络交换机框架
 *
 * 停止并销毁各 CPU 的转发线程，注销 "netswitch" 设备类。
 */
extern void vmm_netswitch_exit(void);

/**
 * @brief 初始化网络端口框架
 *
 * 注册 "netport" 设备类。
 *
 * @return 成功返回 VMM_OK；设备类注册失败时返回其错误码
 */
extern int  vmm_netport_init(void);
/**
 * @brief 退出网络端口框架
 *
 * 注销 "netport" 设备类。
 *
 * @note 本声明为 void，而 vmm_netport.c 中的定义返回 int，两者不一致。
 */
extern void vmm_netport_exit(void);

/**
 * @brief 初始化网络设备框架（当前无实现）
 *
 * @return 无法从代码确认；当前代码树中未找到该接口的定义
 *
 * @note 当前代码树中只找到该声明，未找到对应定义或调用点。
 */
extern int  vmm_netdev_init(void);
/**
 * @brief 退出网络设备框架（当前无实现）
 *
 * @note 当前代码树中只找到该声明，未找到对应定义或调用点。
 */
extern void vmm_netdev_exit(void);

/**
 * @brief 注册 hub 网络交换机策略
 *
 * @return 成功返回 VMM_OK；策略注册失败时返回其错误码
 */
extern int  vmm_hub_init(void);
/**
 * @brief 注销 hub 网络交换机策略
 *
 * 注销时会销毁该策略创建的全部 hub 交换机实例。
 */
extern void vmm_hub_exit(void);

/**
 * @brief 注册 bridge 网络交换机策略
 *
 * @return 成功返回 VMM_OK；策略注册失败时返回其错误码
 */
extern int  vmm_bridge_init(void);
/**
 * @brief 注销 bridge 网络交换机策略
 *
 * 注销时会销毁该策略创建的全部 bridge 交换机实例。
 */
extern void vmm_bridge_exit(void);

#endif
