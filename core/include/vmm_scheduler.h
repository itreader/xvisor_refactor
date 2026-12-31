/**
 * Copyright (c) 2010 Anup Patel.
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
 * @file vmm_scheduler.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Hypervisor 调度器接口
 *
 * @details 管理每个主机 CPU 上的就绪队列、当前 VCPU 与空闲 VCPU，
 *          并处理抢占、时间片轮转、中断上下文重调度及调度统计。
 */
#ifndef _VMM_SCHEDULER_H__
#define _VMM_SCHEDULER_H__

#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief 禁用当前 VCPU 的抢占
 *
 * @note 仅在非中断上下文且存在当前 VCPU 时增加其抢占计数。
 */
void vmm_scheduler_preempt_disable(void);

/**
 * @brief 启用当前 VCPU 的抢占
 *
 * @note 仅在非中断上下文且抢占计数非 0 时减少计数。
 */
void vmm_scheduler_preempt_enable(void);

/**
 * @brief 在孤儿 VCPU 上下文中触发一次调度
 *
 * @param regs 发生抢占时的寄存器上下文
 *
 * @note 由架构相关代码在需要抢占孤儿 VCPU 时调用，直接进入调度器
 *       切换流程。
 */
void vmm_scheduler_preempt_orphan(arch_regs_t *regs);

/**
 * @brief 请求指定主机 CPU 重新调度
 *
 * @param host_cpu 目标主机 CPU 编号
 * @return VMM_OK 表示请求已提交或目标就是当前 CPU；
 *         VMM_ERR_INVALID 表示 CPU 编号非法；VMM_ERR_NOTAVAIL 表示
 *         目标 CPU 不在线
 *
 * @note 目标为当前 CPU 时直接返回，实际切换由调用者完成；对同一
 *       目标重复请求可能被合并。
 */
int vmm_scheduler_force_resched(uint32_t host_cpu);

/**
 * @brief 获取 VCPU 的当前状态和运行统计
 *
 * @param vcpu 目标 VCPU
 * @param state 返回当前 VCPU 状态（VMM_VCPU_STATE_xxx），可为 NULL
 * @param priority 返回 VCPU 优先级，可为 NULL
 * @param host_cpu 返回 VCPU 所在主机 CPU 编号，可为 NULL
 * @param reset_count 返回复位次数，可为 NULL
 * @param last_reset_nsecs 返回距上次复位的纳秒数，可为 NULL
 * @param ready_nsecs 返回就绪状态累计时间（纳秒），可为 NULL
 * @param running_nsecs 返回运行状态累计时间（纳秒），可为 NULL
 * @param paused_nsecs 返回暂停状态累计时间（纳秒），可为 NULL
 * @param halted_nsecs 返回停止状态累计时间（纳秒），可为 NULL
 * @param system_nsecs 返回系统时间统计（纳秒），可为 NULL
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 vcpu 为空；其它为
 *         查询主机 CPU 或同步系统时间的错误码
 *
 * @note 读取前会向该 VCPU 所在主机 CPU 发起系统时间同步（不等待
 *       完成），并更新当前状态对应的累计时间。
 */
int vmm_scheduler_get_status(
    vmm_vcpu_t *vcpu, uint32_t *state, uint8_t *priority, uint32_t *host_cpu, uint32_t *reset_count, uint64_t *last_reset_nsecs,
    uint64_t *ready_nsecs, uint64_t *running_nsecs, uint64_t *paused_nsecs, uint64_t *halted_nsecs, uint64_t *system_nsecs);

/**
 * @brief 请求将 VCPU 切换到新状态
 *
 * @param vcpu 目标 VCPU
 * @param new_state 目标状态（VMM_VCPU_STATE_xxx）
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 vcpu 为空；
 *         VMM_ERR_INVALID 表示状态转换非法；其它为调度算法或
 *         跨 CPU 重调度错误码
 *
 * @note 状态成功改变后会触发必要的抢占或跨 CPU 重调度；失败时
 *       打印告警并触发 WARN_ON。
 */
int vmm_scheduler_state_change(vmm_vcpu_t *vcpu, uint32_t new_state);

/**
 * @brief 获取 VCPU 当前所在的主机 CPU 编号
 *
 * @param vcpu 目标 VCPU
 * @param host_cpu 返回主机 CPU 编号的位置
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 vcpu 或 host_cpu 为空
 */
int vmm_scheduler_get_hcpu(vmm_vcpu_t *vcpu, uint32_t *host_cpu);

/**
 * @brief 检查 VCPU 是否分配给当前主机 CPU
 *
 * @param vcpu 目标 VCPU
 * @return VCPU 的 host_cpu 等于当前处理器编号时返回 TRUE；vcpu 为空
 *         或分配给其它 CPU 时返回 FALSE
 *
 * @note 本函数只比较所属主机 CPU，不检查 VCPU 是否处于 RUNNING 状态。
 */
bool vmm_scheduler_check_current_hcpu(vmm_vcpu_t *vcpu);

/**
 * @brief 设置 VCPU 的主机 CPU，并在需要时触发迁移
 *
 * @param vcpu 目标 VCPU
 * @param host_cpu 目标主机 CPU 编号
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 vcpu 为空；
 *         VMM_ERR_INVALID 表示 host_cpu 不在 VCPU 的亲和性掩码中
 *
 * @note 若 VCPU 处于 READY 或 RUNNING 状态，会在原主机 CPU 上异步
 *       完成就绪队列迁移；其它状态直接更新 host_cpu。目标与当前
 *       值相同时不做任何操作。
 */
int vmm_scheduler_set_hcpu(vmm_vcpu_t *vcpu, uint32_t host_cpu);

/**
 * @brief 通知调度器进入中断处理
 *
 * @param regs 中断发生时的寄存器上下文
 * @param vcpu_context 为 TRUE 表示本次由客户机 VCPU 的同步陷入进入；
 *                     为 FALSE 表示由中断进入
 *
 * @note 记录进入时间戳和 regs，清除“退出时让出”标志；中断上下文
 *       标志取 vcpu_context 的反值（陷入时清除，中断时置位）。
 */
void vmm_scheduler_irq_enter(arch_regs_t *regs, bool vcpu_context);

/**
 * @brief 获取当前 CPU 保存的中断寄存器上下文
 *
 * @return 指向中断寄存器上下文的指针；当前不在中断处理中时返回 NULL
 */
arch_regs_t *vmm_scheduler_irq_regs(void);

/**
 * @brief 通知调度器退出中断处理
 *
 * @param regs 中断返回时的寄存器上下文
 *
 * @note 当前 VCPU 不是 RUNNING 或设置了退出时让出标志时，先执行
 *       一次调度；随后处理 VCPU 中断并累计中断/异常处理时间。
 */
void vmm_scheduler_irq_exit(arch_regs_t *regs);

/**
 * @brief 查询当前 CPU 是否处于中断上下文
 *
 * @return 处于中断上下文返回 TRUE，否则返回 FALSE
 */
bool vmm_scheduler_irq_context(void);

/**
 * @brief 查询当前 CPU 是否运行在孤儿 VCPU 上下文
 *
 * @return 存在当前 VCPU、不在中断上下文且该 VCPU 不是普通客户机
 *         VCPU 时返回 TRUE，否则返回 FALSE
 */
bool vmm_scheduler_orphan_context(void);

/**
 * @brief 查询当前 CPU 是否运行在普通客户机 VCPU 上下文
 *
 * @return 存在当前 VCPU、不在中断上下文且该 VCPU 是普通客户机
 *         VCPU 时返回 TRUE，否则返回 FALSE
 */
bool vmm_scheduler_normal_context(void);

/**
 * @brief 获取指定主机 CPU 上指定优先级的就绪 VCPU 数量
 *
 * @param host_cpu 主机 CPU 编号
 * @param priority 优先级
 * @return 就绪 VCPU 数量；CPU 编号非法、CPU 离线或优先级越界时返回 0
 */
uint32_t vmm_scheduler_ready_count(uint32_t host_cpu, uint8_t priority);

/**
 * @brief 获取指定主机 CPU 的调度统计采样周期
 *
 * @param host_cpu 主机 CPU 编号
 * @return 采样周期（纳秒）；CPU 编号非法或离线时返回默认采样周期
 */
uint64_t vmm_scheduler_get_sample_period(uint32_t host_cpu);

/**
 * @brief 设置指定主机 CPU 的调度统计采样周期
 *
 * @param host_cpu 主机 CPU 编号
 * @param period 新的采样周期（纳秒）
 *
 * @note CPU 编号非法或离线时不做任何操作。
 */
void vmm_scheduler_set_sample_period(uint32_t host_cpu, uint64_t period);

/**
 * @brief 获取最近一个采样周期内处理中断所消耗的时间
 *
 * @param host_cpu 主机 CPU 编号
 * @return 中断处理时间（纳秒）；CPU 编号非法或离线时返回 0
 */
uint64_t vmm_scheduler_irq_time(uint32_t host_cpu);

/**
 * @brief 获取最近一个采样周期内空闲 VCPU 的运行时间
 *
 * @param host_cpu 主机 CPU 编号
 * @return 空闲时间（纳秒）；CPU 编号非法或离线时返回 0
 */
uint64_t vmm_scheduler_idle_time(uint32_t host_cpu);

/**
 * @brief 获取指定主机 CPU 的空闲 VCPU
 *
 * @param host_cpu 主机 CPU 编号
 * @return 空闲 VCPU 指针；CPU 编号非法或离线时返回 NULL
 */
vmm_vcpu_t *vmm_scheduler_idle_vcpu(uint32_t host_cpu);

/**
 * @brief 获取当前 CPU 正在运行的 VCPU
 *
 * @return 当前 VCPU 指针；没有当前 VCPU 时返回 NULL
 */
vmm_vcpu_t *vmm_scheduler_current_vcpu(void);

/**
 * @brief 获取当前 VCPU 的优先级
 *
 * @return 当前 VCPU 的优先级；没有当前 VCPU 时返回
 *         VMM_VCPU_MAX_PRIORITY
 */
uint8_t vmm_scheduler_current_priority(void);

/**
 * @brief 获取当前 VCPU 所属的客户机
 *
 * @return 客户机指针；没有当前 VCPU 时返回 NULL
 */
struct vmm_guest *vmm_scheduler_current_guest(void);

/**
 * @brief 当前 VCPU 主动让出 CPU
 *
 * @note 不得在中断上下文中调用；在中断上下文或没有当前 VCPU 时会
 *       触发内核 panic。仅当 VCPU 处于 RUNNING 状态时才切换到
 *       READY 状态并重新入队。
 */
void vmm_scheduler_yield(void);

/**
 * @brief 初始化调度器
 *
 * @return VMM_OK 表示成功；其它为 CPU 热插拔通知器注册错误码
 *
 * @note 通过 CPU 热插拔启动回调为每个主机 CPU 创建就绪队列、空闲
 *       VCPU 和调度定时器事件。
 */
int vmm_scheduler_init(void);

#endif
