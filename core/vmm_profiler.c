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
 * @file vmm_profiler.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief Hypervisor 性能分析器（Profiler）实现
 */

#include <arch_atomic.h>
#include <arch_atomic64.h>
#include <arch_cpu.h>
#include <libs/kallsyms.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_profiler.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>

typedef void (*vmm_profile_callback_t)(void *, void *);

/**
 * @brief   性能分析器控制结构
 */
struct vmm_profiler_ctrl {
    bool                      is_active;                     /**< 分析器是否已启动 */
    bool                      is_in_trace[CONFIG_CPU_COUNT]; /**< 各 CPU 回调重入标记 */
    struct vmm_profiler_stat *stat;                          /**< 统计数组（下标为 kallsyms 符号位置） */
};

static struct vmm_profiler_ctrl pctrl;

/**
 * @brief          默认空性能分析回调（无操作）
 *
 * @param[in]      ip        函数指令地址
 * @param[in]      parent_ip 父函数调用地址（用于调用栈追踪）
 *
 * @note           性能分析器未启动时作为默认回调，不做任何操作
 */
static __notrace void vmm_profile_none(void *ip, void *parent_ip)
{
    /* 默认空实现 */
}

static vmm_profile_callback_t _vmm_profile_enter = vmm_profile_none;
static vmm_profile_callback_t _vmm_profile_exit  = vmm_profile_none;

/**
 * @brief          CygProfiler 函数入口钩子
 *
 * @param[in]      ip        被调用函数的指令地址
 * @param[in]      parent_ip 调用者函数的指令地址
 *
 * @note           由编译器插桩（-finstrument-functions）在每个函数入口自动调用，
 *                 转发给当前注册的进入回调
 */
void __notrace __cyg_profile_func_enter(void *ip, void *parent_ip)
{
    (*_vmm_profile_enter)(ip, parent_ip);
}

/**
 * @brief          CygProfiler 函数退出钩子
 *
 * @param[in]      ip        被调用函数的指令地址
 * @param[in]      parent_ip 调用者函数的指令地址
 *
 * @note           由编译器插桩（-finstrument-functions）在每个函数出口自动调用，
 *                 转发给当前注册的退出回调
 */
void __notrace __cyg_profile_func_exit(void *ip, void *parent_ip)
{
    (*_vmm_profile_exit)(ip, parent_ip);
}

/**
 * @brief          性能分析进入回调：累计函数被调用的次数
 *
 * @param[in]      ip        函数指令地址（作为 kallsyms 索引）
 * @param[in]      parent_ip 调用者指令地址
 *
 * @note           借助 is_in_trace 防止重入；超出 VMM_PROFILE_OTHER_INDEX 的
 *                 调用者统一聚合计数；time_per_call 先暂存时间戳，退出时换算耗时
 */
static void __notrace vmm_profile_enter(void *ip, void *parent_ip)
{
    int                     index;
    int                     parent_index;
    int                     i;
    vmm_profiler_counter_t *ptr;
    int                     cpu_id = vmm_smp_processor_id();

    if (pctrl.is_in_trace[cpu_id]) {
        return;
    }

    pctrl.is_in_trace[cpu_id] = TRUE;

    index                     = kallsyms_get_symbol_pos((long uint32_t)ip, NULL, NULL);
    parent_index              = kallsyms_get_symbol_pos((long uint32_t)parent_ip, NULL, NULL);

retry:
    i = 0;

    while (pctrl.stat[index].counter[i].parent_index && (i < (VMM_PROFILE_OTHER_INDEX))) {
        if (pctrl.stat[index].counter[i].parent_index == parent_index) {
            break;
        }

        i++;
    }

    if (i < VMM_PROFILE_OTHER_INDEX) {
        if (pctrl.stat[index].counter[i].parent_index == 0) {
            pctrl.stat[index].counter[i].parent_index = parent_index;
            goto retry;
        } else {
            ptr = &pctrl.stat[index].counter[i];
        }
    } else {
        ptr = &pctrl.stat[index].counter[VMM_PROFILE_OTHER_INDEX];
    }

    arch_atomic_add(&ptr->count, 1);
    /*
     * we use time_per_call as a temporary variable, it will be
     * filled in later on with a meaningfull value.
     */
    arch_atomic64_add(&ptr->time_per_call, vmm_timer_timestamp_for_profile());

    pctrl.is_in_trace[cpu_id] = FALSE;
}

/**
 * @brief          性能分析退出回调：累计函数执行时间
 *
 * @param[in]      ip        函数指令地址（作为 kallsyms 索引）
 * @param[in]      parent_ip 调用者指令地址
 *
 * @note           用 time_per_call 暂存的进入时间戳换算本次执行耗时，
 *                 并累加到 total_time
 */
static void __notrace vmm_profile_exit(void *ip, void *parent_ip)
{
    int                     index;
    int                     parent_index;
    int                     i;
    uint64_t                time;
    uint64_t                previous;
    vmm_profiler_counter_t *ptr;
    int                     cpu_id = vmm_smp_processor_id();

    if (pctrl.is_in_trace[cpu_id]) {
        return;
    }

    pctrl.is_in_trace[cpu_id] = TRUE;

    index                     = kallsyms_get_symbol_pos((long uint32_t)ip, NULL, NULL);
    parent_index              = kallsyms_get_symbol_pos((long uint32_t)parent_ip, NULL, NULL);

    i                         = 0;

    while (pctrl.stat[index].counter[i].parent_index && (i < (VMM_PROFILE_OTHER_INDEX))) {
        if (pctrl.stat[index].counter[i].parent_index == parent_index) {
            break;
        }

        i++;
    }

    if (i < VMM_PROFILE_OTHER_INDEX) {
        if (pctrl.stat[index].counter[i].parent_index == 0) {
            goto out;
        } else {
            ptr = &pctrl.stat[index].counter[i];
        }
    } else {
        ptr = &pctrl.stat[index].counter[VMM_PROFILE_OTHER_INDEX];
    }

    time     = vmm_timer_timestamp_for_profile();
    previous = arch_atomic64_read(&ptr->time_per_call);

    /*
     * we use time_per_call as a temporary variable, it will be
     * filled in later on with a meaningfull value.
     */
    if (time >= previous) {
        arch_atomic64_add(&ptr->total_time, time - previous);
        arch_atomic64_sub(&ptr->time_per_call, previous);
    } else {
        arch_atomic64_sub(&ptr->time_per_call, time);
    }

out:
    pctrl.is_in_trace[cpu_id] = FALSE;
}

/**
 * @brief          查询性能分析器是否处于活动状态
 *
 * @return         活动返回 TRUE，否则返回 FALSE
 */
bool __notrace vmm_profiler_isactive(void)
{
    return pctrl.is_active;
}

/**
 * @brief          启动性能分析器
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示已在活动状态
 *
 * @note           启动时清空各 CPU 重入标记并重置全部统计数据
 */
int __notrace vmm_profiler_start(void)
{
    if (!vmm_profiler_isactive()) {
        int i;

        for (i = 0; i < CONFIG_CPU_COUNT; i++) {
            pctrl.is_in_trace[i] = FALSE;
        }

        memset(pctrl.stat, 0, sizeof(struct vmm_profiler_stat) * kallsyms_num_syms);

        _vmm_profile_enter = vmm_profile_enter;
        _vmm_profile_exit  = vmm_profile_exit;

        pctrl.is_active    = TRUE;
    } else {
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

/**
 * @brief          停止性能分析器
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示未处于活动状态
 */
int __notrace vmm_profiler_stop(void)
{
    if (vmm_profiler_isactive()) {
        pctrl.is_active    = FALSE;

        _vmm_profile_enter = vmm_profile_none;
        _vmm_profile_exit  = vmm_profile_none;
    } else {
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

/**
 * @brief          获取性能分析统计数据数组
 *
 * @return         指向统计数组的指针（每个内核符号对应一项）
 *
 * @note           数组长度等于内核符号数量（kallsyms_num_syms）
 */
struct vmm_profiler_stat *vmm_profiler_get_stat_array(void)
{
    return pctrl.stat;
}

/**
 * @brief          初始化性能分析器（分配统计数组）
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示内存分配失败
 */
int __init vmm_profiler_init(void)
{
    pctrl.stat = vmm_zalloc(sizeof(struct vmm_profiler_stat) * kallsyms_num_syms);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (pctrl.stat == NULL) {
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}
