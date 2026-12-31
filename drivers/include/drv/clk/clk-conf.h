/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file clk-conf.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief device tree config helper APIs for clocking framework
 *
 * Adapted from linux/include/linux/clk/clk-conf.h
 *
 * Copyright (C) 2014 Samsung Electronics Co., Ltd.
 * Sylwester Nawrocki <s.nawrocki@samsung.com>
 *
 * The original source is licensed under GPL.
 */

#ifndef __CLK_CONF_H__
#define __CLK_CONF_H__

#include <vmm_types.h>

struct vmm_device_tree_node;
typedef struct vmm_device_tree_node vmm_device_tree_node_t;

#if defined(CONFIG_OF) && defined(CONFIG_COMMON_CLK)
int of_clock_set_defaults(vmm_device_tree_node_t *node, bool clock_supplier);
#else
/**
 * @brief 未启用设备树或通用时钟框架时的空实现
 *
 * `CONFIG_OF` 与 `CONFIG_COMMON_CLK` 未同时打开时使用，不做任何时钟设置。
 *
 * @param[in] node           目标时钟消费设备节点（桩内未使用）
 * @param[in] clock_supplier 该节点自身即时钟提供方（桩内未使用）
 * @return 恒为 0，表示"没有需要设置的默认时钟"
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
static inline int of_clock_set_defaults(vmm_device_tree_node_t *node, bool clock_supplier)
{
    return 0;
}
#endif

#endif
