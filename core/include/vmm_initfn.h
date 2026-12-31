/**
 * Copyright (c) 2017 Anup Patel.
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
 * @file vmm_initfn.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 基于设备树的初始化函数接口
 *
 * @details 通过设备树节点 ID 表登记初始化回调，并在启动过程的不同阶段
 *          （nascent、early、final）遍历设备树，对匹配的节点调用对应回调。
 */
#ifndef _VMM_INITFN_H__
#define _VMM_INITFN_H__

#include <vmm_compiler.h>
#include <vmm_device_tree.h>
#include <vmm_types.h>

/**
 * @brief 基于设备树节点的初始化回调函数类型
 *
 * 回调入参为匹配到的设备树节点；返回 0 表示成功，非 0 表示失败
 * （仅用于告警输出）。
 */
typedef int (*vmm_initfn_t)(vmm_device_tree_node_t *);

/** @name 初始化函数声明宏
 * @{
 */

/**
 * @brief 声明最终（final）阶段初始化函数
 *
 * name 为节点 ID 表项的唯一标识符，compat 为匹配的设备树 compatible
 * 字符串，fn 为初始化回调（类型为 vmm_initfn_t）。
 */
#define VMM_INITFN_DECLARE_FINAL(name, compat, fn)   VMM_DEVICE_TREE_NIDTBL_ENTRY(name, "initfn_final", "", "", compat, fn)

/**
 * @brief 声明早期（early）阶段初始化函数
 *
 * name 为节点 ID 表项的唯一标识符，compat 为匹配的设备树 compatible
 * 字符串，fn 为初始化回调（类型为 vmm_initfn_t）。
 */
#define VMM_INITFN_DECLARE_EARLY(name, compat, fn)   VMM_DEVICE_TREE_NIDTBL_ENTRY(name, "initfn_early", "", "", compat, fn)

/**
 * @brief 声明初始（nascent）阶段初始化函数
 *
 * name 为节点 ID 表项的唯一标识符，compat 为匹配的设备树 compatible
 * 字符串，fn 为初始化回调（类型为 vmm_initfn_t）。
 */
#define VMM_INITFN_DECLARE_NASCENT(name, compat, fn) VMM_DEVICE_TREE_NIDTBL_ENTRY(name, "initfn_nascent", "", "", compat, fn)

/** @} */

/**
 * @brief 执行初始（nascent）阶段的初始化函数
 *
 * @return 始终返回 VMM_OK
 *
 * @details 创建 "initfn_nascent" 子系统的节点 ID 匹配表，遍历设备树并为
 *          每个匹配节点调用登记的初始化回调；回调返回的错误仅在
 *          CONFIG_VERBOSE_MODE 下打印告警。
 */
int vmm_initfn_nascent(void);

/**
 * @brief 执行早期（early）阶段的初始化函数
 *
 * @return 始终返回 VMM_OK
 *
 * @details 创建 "initfn_early" 子系统的节点 ID 匹配表，遍历设备树并为
 *          每个匹配节点调用登记的初始化回调；回调返回的错误仅在
 *          CONFIG_VERBOSE_MODE 下打印告警。
 */
int vmm_initfn_early(void);

/**
 * @brief 执行最终（final）阶段的初始化函数
 *
 * @return 始终返回 VMM_OK
 *
 * @details 创建 "initfn_final" 子系统的节点 ID 匹配表，遍历设备树并为
 *          每个匹配节点调用登记的初始化回调；回调返回的错误仅在
 *          CONFIG_VERBOSE_MODE 下打印告警。
 */
int vmm_initfn_final(void);

#endif
