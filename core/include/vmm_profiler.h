/**
 * Copyright (c) 2011 Jean-Christophe Dubois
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
 * @file vmm_profiler.h
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief Hypervisor 性能分析器（Profiler）接口
 *
 * @details 在 CONFIG_PROFILE 使能时，借助编译器插桩记录各内核符号的调用
 *          次数和执行时间。每个符号维护一组计数器，按调用者（父符号）
 *          区分，无法区分的调用者聚合到“其它”计数器。
 */

#ifndef _VMM_PROFILER_H__
#define _VMM_PROFILER_H__

#include <vmm_types.h>

/** @brief 每个内核符号最多保存的计数器个数 */
#define VMM_PROFILE_ARRAY_SIZE   15
/** @brief “其它调用者”聚合计数器的下标 */
#define VMM_PROFILE_OTHER_INDEX  (VMM_PROFILE_ARRAY_SIZE - 1)
/** @brief 标识“其它调用者”聚合计数器的父符号下标（由统计工具设置） */
#define VMM_PROFILE_OTHER_PARENT 0xffffffff

/**
 * @brief 性能分析计数器
 *
 * 记录某个内核符号在特定调用者下的调用次数与耗时。
 */
typedef struct vmm_profiler_counter {
    uint32_t   index;         /**< 被统计符号在 kallsyms 中的下标 */
    uint32_t   parent_index;  /**< 调用者符号下标；0 表示空槽位 */
    atomic_t   count;         /**< 调用次数 */
    atomic64_t total_time;    /**< 累计执行时间（纳秒） */
    atomic64_t time_per_call; /**< 平均每次调用耗时；追踪期间临时用于累计进入时间戳 */
} vmm_profiler_counter_t;

/**
 * @brief 单个内核符号的性能分析统计
 */
struct vmm_profiler_stat {
    vmm_profiler_counter_t counter[VMM_PROFILE_ARRAY_SIZE]; /**< 按调用者区分的计数器数组 */
};

/**
 * @brief 查询性能分析器是否处于活动状态
 *
 * @return 已启动返回 TRUE，否则返回 FALSE
 */
bool vmm_profiler_isactive(void);

/**
 * @brief 启动性能分析器
 *
 * @return 成功返回 VMM_OK；分析器已处于活动状态时返回 VMM_ERR_FAIL
 *
 * @details 清空各 CPU 的重入标记和全部统计数据，并启用进入/退出钩子。
 */
int vmm_profiler_start(void);

/**
 * @brief 停止性能分析器
 *
 * @return 成功返回 VMM_OK；分析器未处于活动状态时返回 VMM_ERR_FAIL
 *
 * @details 停用进入/退出钩子，统计数据保留供后续读取。
 */
int vmm_profiler_stop(void);

/**
 * @brief 获取性能分析统计数据数组的基址
 *
 * @return 指向统计数据数组的指针；尚未初始化时返回 NULL
 *
 * @note 数组按 kallsyms 符号下标索引，长度为 kallsyms_num_syms。
 */
struct vmm_profiler_stat *vmm_profiler_get_stat_array(void);

/**
 * @brief 初始化性能分析器
 *
 * @return 成功返回 VMM_OK；内存分配失败返回 VMM_ERR_FAIL
 *
 * @details 按内核符号数量分配统计数组并清零。
 */
int vmm_profiler_init(void);

#endif
