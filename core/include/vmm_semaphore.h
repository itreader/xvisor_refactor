/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file vmm_semaphore.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 计数信号量（Semaphore）接口
 *
 * @details 信号量维护可用计数、计数上限和等待可用计数的 VCPU
 *          等待队列，并按 VCPU 记录持有计数，以便 VCPU 销毁时
 *          自动归还其持有的信号量。
 */

#ifndef __VMM_SEMAPHORE_H__
#define __VMM_SEMAPHORE_H__

#include <vmm_types.h>
#include <vmm_waitqueue.h>

/**
 * @brief 计数信号量
 */
typedef struct vmm_semaphore {
    uint32_t         limit;      /**< 计数上限（必须大于 0） */
    uint32_t         value;      /**< 当前可用计数 */
    double_list_t    res_list;   /**< 按 VCPU 记录持有计数的资源链表 */
    vmm_wait_queue_t wait_queue; /**< 等待可用计数的 VCPU 等待队列 */
} vmm_semaphore_t;

/**
 * @brief 初始化信号量
 *
 * @param __sem 信号量指针
 * @param __lim 计数上限
 * @param __val 初始可用计数
 */
#define INIT_SEMAPHORE(__sem, __lim, __val)                                                                                                          \
    do {                                                                                                                                             \
        (__sem)->limit = (__lim);                                                                                                                    \
        (__sem)->value = (__val);                                                                                                                    \
        INIT_LIST_HEAD(&((__sem)->res_list));                                                                                                        \
        INIT_WAITQUEUE(&(__sem)->wait_queue, (__sem));                                                                                               \
    } while (0)

/**
 * @brief 信号量静态初始化器
 *
 * @param __sem 信号量变量名
 * @param __lim 计数上限
 * @param __val 初始可用计数
 */
#define __SEMAPHORE_INITIALIZER(__sem, __lim, __val)                                                                                                 \
    {                                                                                                                                                \
        .limit = (__lim), .value = (__val), .res_list = {&(__sem).res_list, &(__sem).res_list},                                                      \
        .wait_queue = __WAITQUEUE_INITIALIZER((__sem).wait_queue, &(__sem)),                                                                         \
    }

/**
 * @brief 定义并初始化一个信号量变量
 *
 * @param __sem 信号量变量名
 * @param __lim 计数上限
 * @param __val 初始可用计数
 */
#define DEFINE_SEMAPHORE(__sem, __lim, __val) vmm_semaphore_t __sem = __SEMAPHORE_INITIALIZER(__sem, __lim, __val)

/**
 * @brief 获取信号量当前可用计数
 *
 * @param sem 信号量指针
 * @return 当前可用计数（读取时持有等待队列锁）
 */
uint32_t vmm_semaphore_avail(vmm_semaphore_t *sem);

/**
 * @brief 获取信号量计数上限
 *
 * @param sem 信号量指针
 * @return 计数上限
 */
uint32_t vmm_semaphore_limit(vmm_semaphore_t *sem);

/**
 * @brief 释放信号量（V 操作）
 *
 * 若计数未达上限则增加可用计数并唤醒等待队列中的首个等待者，
 * 同时递减当前 VCPU（找不到时取首个持有者）记录的持有计数。
 *
 * @param sem 信号量指针
 * @return VMM_OK 表示成功；VMM_ERR_INVALID 表示计数已达上限
 */
int vmm_semaphore_up(vmm_semaphore_t *sem);

/**
 * @brief 获取信号量（P 操作）
 *
 * 无可用计数时阻塞当前 VCPU，直至被唤醒；调用者必须处于孤儿
 * （orphan）上下文。获取成功后记录当前 VCPU 的持有计数。
 *
 * @param sem 信号量指针
 * @return VMM_OK 表示成功；其它为错误码
 */
int vmm_semaphore_down(vmm_semaphore_t *sem);

/**
 * @brief 带超时获取信号量（P 操作）
 *
 * 无可用计数时阻塞等待，直至被唤醒或超时；调用者必须处于孤儿
 * （orphan）上下文。
 *
 * @param sem 信号量指针
 * @param timeout 超时时间指针，单位纳秒：输入为相对超时时间，
 *                成功返回时更新为剩余时间，超时时为 0；为 NULL 时
 *                无限期等待
 * @return VMM_OK 表示成功；VMM_ERR_TIMEDOUT 表示超时；其它为错误码
 */
int vmm_semaphore_down_timeout(vmm_semaphore_t *sem, uint64_t *timeout);

#endif /* __VMM_SEMAPHORE_H__ */
