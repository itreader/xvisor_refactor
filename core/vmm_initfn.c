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
 * @file vmm_initfn.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 基于设备树的初始化函数实现
 */

#include <vmm_error.h>
#include <vmm_initfn.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

/**
 * @brief          设备树节点匹配回调：执行匹配节点的初始化函数
 *
 * @param[in]      node  匹配到的设备树节点
 * @param[in]      match 匹配条目（其 data 成员为初始化函数指针）
 * @param[in]      data  回调私有数据（未使用）
 */
static void __init initfn_nidtable_found(vmm_device_tree_node_t *node, const struct vmm_device_tree_nodeid *match, void *data)
{
    int          err;
    vmm_initfn_t init_fn = match->data;

    if (!init_fn) {
        return;
    }

    err = init_fn(node);
#ifdef CONFIG_VERBOSE_MODE

    if (err) {
        vmm_printf("%s: CPU%d Init %s node failed (error %d)\n", __func__, vmm_smp_processor_id(), node->name, err);
    }

#else
    (void)err;
#endif
}

/**
 * @brief          创建设备树节点 ID 匹配表并执行匹配到的初始化函数
 *
 * @param[in]      subsys 初始化阶段名称（即节点 ID 表中的 subsystem 字段）
 *
 * @return         始终返回 VMM_OK
 *
 * @note           未找到对应子系统的节点 ID 表时直接返回 VMM_OK
 */
static int initfn_do(const char *subsys)
{
    const struct vmm_device_tree_nodeid *matches;

    matches = vmm_device_tree_nidtable_create_matches(subsys);

    if (!matches) {
        return VMM_OK;
    }

    vmm_device_tree_iterate_matching(NULL, matches, initfn_nidtable_found, NULL);

    if (matches != NULL) {
        vmm_device_tree_nidtable_destroy_matches(matches);
    }

    return VMM_OK;
}

/**
 * @brief          执行初始（nascent）阶段的初始化函数
 *
 * @return         始终返回 VMM_OK
 */
int __init vmm_initfn_nascent(void)
{
    return initfn_do("initfn_nascent");
}

/**
 * @brief          执行早期（early）阶段的初始化函数
 *
 * @return         始终返回 VMM_OK
 */
int __init vmm_initfn_early(void)
{
    return initfn_do("initfn_early");
}

/**
 * @brief          执行最终（final）阶段的初始化函数
 *
 * @return         始终返回 VMM_OK
 */
int __init vmm_initfn_final(void)
{
    return initfn_do("initfn_final");
}
