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
 * @file vmm_platform.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 平台总线（Platform Bus）接口
 *
 * @details 提供平台设备的查找、探测和匹配接口，以及设备引脚控制
 *          （pinctrl）的绑定/初始化钩子。平台设备以设备树节点为基础创建，
 *          由平台总线负责与驱动匹配。
 */

#ifndef __VMM_PLATFORM_H_
#define __VMM_PLATFORM_H_

#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_types.h>

/** @brief 平台总线实例 */
extern vmm_bus_t platform_bus;

/**
 * @brief 为设备绑定引脚控制（pinctrl）
 *
 * @param dev 设备结构体指针
 * @return 成功返回 VMM_OK；需要延迟探测时返回 VMM_ERR_PROBE_DEFER
 */
int vmm_platform_pinctrl_bind(vmm_device_t *dev);

/**
 * @brief 初始化设备已绑定的引脚控制
 *
 * @param dev 设备结构体指针
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_platform_pinctrl_init(vmm_device_t *dev);

/**
 * @brief 获取平台设备驱动匹配表命中的设备树节点 ID
 *
 * @param dev 设备结构体指针
 * @return 匹配的节点 ID 条目指针；设备不在平台总线上、缺少驱动或
 *         匹配表、或未匹配时返回 NULL
 */
const vmm_device_tree_nodeid_t *vmm_platform_match_nodeid(vmm_device_t *dev);

/**
 * @brief 在平台总线上按设备树节点查找设备
 *
 * @param np 设备树节点指针
 * @return 找到时返回设备指针；未找到返回 NULL
 */
vmm_device_t *vmm_platform_find_device_by_node(vmm_device_tree_node_t *np);

/**
 * @brief 探测设备树节点并创建平台设备
 *
 * @param node 设备树节点指针
 * @return 成功返回 VMM_OK；node 为空返回 VMM_ERR_FAIL；内存分配失败返回
 *         VMM_ERR_NOMEM；设备名过长返回 VMM_ERR_OVERFLOW；其它为设备
 *         注册错误码
 *
 * @details 为 node 及其子节点创建平台设备并注册到平台总线；子节点按探测
 *          顺序处理，带 "interrupt-controller" 属性的节点优先于其它节点。
 */
int vmm_platform_probe(vmm_device_tree_node_t *node);

#endif /* __VMM_PLATFORM_H_ */
