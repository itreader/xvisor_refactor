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
 * @file vmm_schedule_algorithm.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 调度算法接口
 *
 * @details 调度器通过本接口管理 VCPU 的调度私有数据和就绪队列。具体实现
 *          由配置选项选择：CONFIG_SECHEDULE_ALGORITHM_PRR（优先级轮转）
 *          或 CONFIG_SECHEDULE_ALGORITHM_PRM（优先级速率单调）。
 */
#ifndef _VMM_SECHEDULE_ALGORITHM_H__
#define _VMM_SECHEDULE_ALGORITHM_H__

#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief 为新创建的 VCPU 建立调度私有数据
 *
 * @param vcpu 指向 VCPU 结构体的指针
 * @return 成功返回 0；vcpu 为空或内存分配失败返回 VMM_ERR_FAIL
 */
int vmm_schedule_algorithm_vcpu_setup(vmm_vcpu_t *vcpu);

/**
 * @brief 清理 VCPU 的调度私有数据
 *
 * @param vcpu 指向 VCPU 结构体的指针
 * @return 成功返回 0；vcpu 为空返回 VMM_ERR_FAIL
 */
int vmm_schedule_algorithm_vcpu_cleanup(vmm_vcpu_t *vcpu);

/**
 * @brief 将 VCPU 加入就绪队列
 *
 * @param rq 指向就绪队列的指针
 * @param vcpu 指向 VCPU 结构体的指针
 * @return 成功返回 0；参数无效或 VCPU 缺少调度私有数据返回 VMM_ERR_FAIL
 */
int vmm_schedule_algorithm_ready_queue_enqueue(void *rq, vmm_vcpu_t *vcpu);

/**
 * @brief 从就绪队列中取出下一个要运行的 VCPU
 *
 * @param rq 指向就绪队列的指针
 * @param next 输出参数，用于返回选中的 VCPU；可为 NULL
 * @param next_time_slice 输出参数，用于返回选中 VCPU 的时间片（纳秒）；可为 NULL
 * @return 成功返回 0；rq 为空返回 VMM_ERR_FAIL；队列中无就绪 VCPU 返回
 *         VMM_ERR_NOTAVAIL
 *
 * @details 选择最高优先级队列中的下一个 VCPU，并将其从队列中移除。
 */
int vmm_schedule_algorithm_ready_queue_dequeue(void *rq, vmm_vcpu_t **next, uint64_t *next_time_slice);

/**
 * @brief 将指定 VCPU 从就绪队列中分离
 *
 * @param rq 指向就绪队列的指针；部分实现不依赖该参数
 * @param vcpu 指向 VCPU 结构体的指针
 * @return 成功返回 0；参数无效或 VCPU 缺少调度私有数据返回 VMM_ERR_FAIL
 */
int vmm_schedule_algorithm_ready_queue_detach(void *rq, vmm_vcpu_t *vcpu);

/**
 * @brief 检查当前 VCPU 是否应被抢占
 *
 * @param rq 指向就绪队列的指针
 * @param current 指向当前 VCPU 结构体的指针
 * @return 存在更高优先级的就绪 VCPU 时返回 TRUE，否则返回 FALSE
 */
bool vmm_schedule_algorithm_ready_queue_prempt_needed(void *rq, vmm_vcpu_t *current);

/**
 * @brief 创建就绪队列
 *
 * @return 成功返回就绪队列指针，内存分配失败返回 NULL
 */
void *vmm_schedule_algorithm_ready_queue_create(void);

/**
 * @brief 销毁就绪队列
 *
 * @param rq 指向就绪队列的指针
 * @return 成功返回 0；rq 为空返回 VMM_ERR_FAIL
 *
 * @note 仅释放就绪队列结构本身，不处理队列中残留的 VCPU。
 */
int vmm_schedule_algorithm_ready_queue_destroy(void *rq);

/**
 * @brief 获取指定优先级的就绪 VCPU 数量
 *
 * @param rq 指向就绪队列的指针
 * @param priority 优先级
 * @return 该优先级的就绪 VCPU 数量；rq 为空返回 -1
 */
int vmm_schedule_algorithm_ready_queue_length(void *rq, uint8_t priority);

#endif
