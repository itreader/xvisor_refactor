/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file vmm_smp.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 对称多处理器（SMP）管理接口
 *
 * @details 提供处理器 ID 查询、硬件 ID 与 CPU 编号互转、引导 CPU 记录，
 *          以及跨 CPU 的同步/异步 IPI 函数调用接口。未启用 CONFIG_SMP
 *          时提供等价的单核实现。
 */

#ifndef __VMM_SMP_H__
#define __VMM_SMP_H__

#include <arch_smp.h>
#include <vmm_cpumask.h>
#include <vmm_error.h>
#include <vmm_types.h>

#if !defined(CONFIG_SMP)
/** @brief 获取当前 SMP 处理器 ID（单核构建下恒为 0） */
#define vmm_smp_processor_id() 0
#else
/** @brief 获取当前 SMP 处理器 ID（由架构 SMP 实现返回） */
#define vmm_smp_processor_id() arch_smp_id()
#endif

/**
 * @brief 获取指定 CPU 编号对应的硬件 ID
 *
 * @param cpu CPU 编号
 * @param hwid 输出硬件 ID 的位置
 * @return VMM_OK 表示成功；hwid 为空或 cpu 不是可能 CPU 时返回
 *         VMM_ERR_INVALID；其它为架构映射错误码
 *
 * @note 单核构建下不调用架构代码，直接将 *hwid 置为 0。
 */
static inline int vmm_smp_map_hwid(uint32_t cpu, uint64_t *hwid)
{
    if (!hwid || !vmm_cpu_possible(cpu)) {
        return VMM_ERR_INVALID;
    }

#if !defined(CONFIG_SMP)
    *hwid = 0;
    return VMM_OK;
#else
    return arch_smp_map_hwid(cpu, hwid);
#endif
}

#if !defined(CONFIG_SMP)
/**
 * @brief 根据硬件 ID 获取 CPU 编号（单核实现）
 *
 * @param hwid 硬件 ID，单核实现中未使用
 * @param cpu 输出 CPU 编号的位置，调用者必须保证非空
 * @return 始终返回 VMM_OK，并将 *cpu 置为 0
 */
static inline int vmm_smp_map_cpuid(uint64_t hwid, uint32_t *cpu)
{
    *cpu = 0;
    return VMM_OK;
}
#else
/**
 * @brief 根据硬件 ID 查找对应的 CPU 编号
 *
 * 遍历所有可能 CPU 的硬件 ID，返回首个匹配项。
 *
 * @param hwid 硬件 ID
 * @param cpu 输出 CPU 编号的位置
 * @return 成功返回 VMM_OK；cpu 为空返回 VMM_ERR_INVALID；
 *         未找到匹配 CPU 返回 VMM_ERR_NOENT；其它为映射错误码
 */
int vmm_smp_map_cpuid(uint64_t hwid, uint32_t *cpu);
#endif

#if !defined(CONFIG_SMP)
/** @brief 获取引导 CPU 的编号（单核构建下恒为 0） */
#define vmm_smp_bootcpu_id() 0
#else
/**
 * @brief 获取引导 CPU 的编号
 *
 * @return 引导 CPU 编号；尚未设置引导 CPU 时返回 UINT_MAX
 */
uint32_t vmm_smp_bootcpu_id(void);
#endif

#if !defined(CONFIG_SMP)
/** @brief 将当前 CPU 记录为引导 CPU（单核构建下为空操作） */
#define vmm_smp_set_bootcpu()
#else
/**
 * @brief 将当前 CPU 记录为引导 CPU
 *
 * @note 仅在尚未设置引导 CPU 且当前 CPU 编号小于 CONFIG_CPU_COUNT
 *       时生效；后续调用不会改变已记录的值。
 */
void vmm_smp_set_bootcpu(void);
#endif

#if !defined(CONFIG_SMP)
/** @brief 判断当前 CPU 是否为引导 CPU（单核构建下恒为 TRUE） */
#define vmm_smp_is_bootcpu() TRUE
#else
/**
 * @brief 判断当前 CPU 是否为引导 CPU
 *
 * @return TRUE 表示当前 CPU 是引导 CPU；未设置引导 CPU 或当前 CPU
 *         不是引导 CPU 时返回 FALSE
 */
bool vmm_smp_is_bootcpu(void);
#endif

/**
 * @brief 执行当前 CPU 上待处理的 IPI 调用
 *
 * @note 在中断上下文中调用：先同步执行全部同步 IPI 回调，再在存在
 *       异步 IPI 时唤醒异步 IPI 处理 VCPU。
 */
void vmm_smp_ipi_exec(void);

#if !defined(CONFIG_SMP)
/**
 * @brief 在目标 CPU 上异步调用函数（单核实现）
 *
 * @param dest 目标 CPU 掩码，单核实现中未使用
 * @param func 被调用的函数
 * @param arg0 传给 func 的第一个参数
 * @param arg1 传给 func 的第二个参数
 * @param arg2 传给 func 的第三个参数
 *
 * @note 单核构建下直接在当前上下文调用 func，不经过 IPI。
 */
static inline void vmm_smp_ipi_async_call(const vmm_cpumask_t *dest, void (*func)(void *, void *, void *), void *arg0, void *arg1, void *arg2)
{
    (func)(arg0, arg1, arg2);
}
#else
/**
 * @brief 向目标 CPU 集合异步发起函数调用
 *
 * @param dest 目标 CPU 掩码
 * @param func 被调用的函数
 * @param arg0 传给 func 的第一个参数
 * @param arg1 传给 func 的第二个参数
 * @param arg2 传给 func 的第三个参数
 *
 * @note dest 或 func 为空时直接返回；掩码包含当前 CPU 时就地同步
 *       调用；离线 CPU 被跳过；其它目标在各自的异步 IPI 处理 VCPU
 *       上下文中执行 func。
 */
void vmm_smp_ipi_async_call(const vmm_cpumask_t *dest, void (*func)(void *, void *, void *), void *arg0, void *arg1, void *arg2);
#endif

#if !defined(CONFIG_SMP)
/**
 * @brief 在目标 CPU 上同步调用函数（单核实现）
 *
 * @param dest 目标 CPU 掩码，单核实现中未使用
 * @param timeout_msecs 超时时间，单核实现中未使用
 * @param func 被调用的函数
 * @param arg0 传给 func 的第一个参数
 * @param arg1 传给 func 的第二个参数
 * @param arg2 传给 func 的第三个参数
 * @return 始终返回 VMM_OK
 *
 * @note 单核构建下直接在当前上下文调用 func。
 */
static inline int vmm_smp_ipi_sync_call(
    const vmm_cpumask_t *dest, uint32_t timeout_msecs, void (*func)(void *, void *, void *), void *arg0, void *arg1, void *arg2)
{
    (func)(arg0, arg1, arg2);
    return VMM_OK;
}
#else
/**
 * @brief 向目标 CPU 集合同步发起函数调用并等待完成
 *
 * @param dest 目标 CPU 掩码
 * @param timeout_msecs 等待超时时间（毫秒）；为 0 时提交后立即返回
 * @param func 被调用的函数
 * @param arg0 传给 func 的第一个参数
 * @param arg1 传给 func 的第二个参数
 * @param arg2 传给 func 的第三个参数
 * @return VMM_OK 表示全部目标 CPU 执行完成（timeout_msecs 为 0 且
 *         存在远端目标时表示已提交、未等待）；VMM_ERR_TIMEDOUT 表示
 *         等待超过 timeout_msecs；VMM_ERR_FAIL 表示 dest 或 func 为空
 *
 * @note 掩码包含当前 CPU 时就地同步调用；离线 CPU 被跳过；远端
 *       回调在目标 CPU 的 IPI 上下文中执行。
 */
int vmm_smp_ipi_sync_call(
    const vmm_cpumask_t *dest, uint32_t timeout_msecs, void (*func)(void *, void *, void *), void *arg0, void *arg1, void *arg2);
#endif

/**
 * @brief 初始化同步 IPI 子系统
 *
 * @return VMM_OK 表示成功；其它为 CPU 热插拔通知器注册错误码
 */
int vmm_smp_sync_ipi_init(void);

/**
 * @brief 初始化异步 IPI 子系统
 *
 * @return VMM_OK 表示成功；其它为 CPU 热插拔通知器注册错误码
 */
int vmm_smp_async_ipi_init(void);

#endif /* __VMM_SMP_H__ */
