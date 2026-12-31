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
 * @file vmm_completion.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 完成量（Completion）接口
 *
 * @details 完成量维护一个完成计数和等待队列，用于一个执行流等待
 *          另一个执行流发出的事件通知；计数大于 0 表示事件已触发。
 */

#ifndef __VMM_COMPLETION_H__
#define __VMM_COMPLETION_H__

#include <vmm_waitqueue.h>

/**
 * @brief   完成量结构体，用于一个执行流等待另一个执行流发出的事件通知
 */
struct vmm_completion {
    uint32_t         done;       /**< 完成计数（大于 0 表示事件已触发） */
    vmm_wait_queue_t wait_queue; /**< 等待队列（挂载等待该完成量的 VCPU） */
};

typedef struct vmm_completion vmm_completion_t;

/**
 * @brief   初始化完成量（完成计数清零并初始化等待队列）
 *
 * @param   cptr 完成量指针
 */
#define INIT_COMPLETION(cptr)                                                                                                                        \
    do {                                                                                                                                             \
        (cptr)->done = 0;                                                                                                                            \
        INIT_WAITQUEUE(&(cptr)->wait_queue, (cptr));                                                                                                 \
    } while (0)

/**
 * @brief   重新初始化完成量以便复用
 *
 * @param   cptr 完成量指针
 *
 * @note    主要用于 complete_all() 之后需要复用完成量的场景
 */
#define REINIT_COMPLETION(cptr)                                                                                                                      \
    do {                                                                                                                                             \
        (cptr)->done = 0;                                                                                                                            \
    } while (0)

/**
 * @brief   完成量静态初始化器
 *
 * @param   cmpl 完成量变量名
 */
#define __COMPLETION_INITIALIZER(cmpl)                                                                                                               \
    {                                                                                                                                                \
        .done = 0, .wait_queue = __WAITQUEUE_INITIALIZER((cmpl).wait_queue, &(cmpl)),                                                                \
    }

/**
 * @brief   声明并初始化一个完成量变量
 *
 * @param   cmpl 完成量变量名
 */
#define DECLARE_COMPLETION(cmpl) vmm_completion_t cmpl = __COMPLETION_INITIALIZER(cmpl)

/**
 * @brief 检查完成量是否已被触发
 *
 * @param cmpl 完成量指针
 * @return 已完成（完成计数非 0）返回 TRUE，否则返回 FALSE
 */
bool vmm_completion_done(vmm_completion_t *cmpl);

/**
 * @brief 无限等待完成量被触发
 *
 * @param cmpl 完成量指针
 * @return VMM_OK 表示成功；其它为错误码
 *
 * @note 等待（或检查）成功后消费一次完成计数（done 减一）；
 *       调用者必须处于孤儿（orphan）上下文
 */
int vmm_completion_wait(vmm_completion_t *cmpl);

/**
 * @brief 带超时等待完成量被触发
 *
 * @param cmpl 完成量指针
 * @param timeout 超时时间指针，单位纳秒：输入为相对超时时间，
 *                成功返回时更新为剩余时间，超时时为 0；为 NULL 时
 *                无限期等待
 * @return VMM_OK 表示成功；VMM_ERR_TIMEDOUT 表示超时；其它为错误码
 *
 * @note 若进入时完成计数已非 0，则直接消费计数并返回 VMM_OK，
 *       不再检查超时；否则完成计数为 0 且输入超时为 0 时立即
 *       返回 VMM_ERR_TIMEDOUT。调用者必须处于孤儿（orphan）上下文
 */
int vmm_completion_wait_timeout(vmm_completion_t *cmpl, uint64_t *timeout);

/**
 * @brief 触发一次完成量（增加完成计数并唤醒首个等待者）
 *
 * @param cmpl 完成量指针
 * @return VMM_OK 表示成功；VMM_ERR_NOENT 表示当前没有等待者；
 *         其它为错误码
 */
int vmm_completion_complete(vmm_completion_t *cmpl);

/**
 * @brief 触发完成量，仅唤醒首个等待者
 *
 * @param cmpl 完成量指针
 * @return VMM_OK 表示成功；VMM_ERR_NOENT 表示触发时没有等待者；
 *         其它为错误码
 *
 * @note 仅当完成计数为 0 时才增加计数并唤醒首个等待者，适用于
 *       多个生产者只需通知一次的场景
 */
int vmm_completion_complete_once(vmm_completion_t *cmpl);

/**
 * @brief 触发完成量，唤醒所有等待者
 *
 * @param cmpl 完成量指针
 * @return VMM_OK 表示成功；VMM_ERR_NOENT 表示当前没有等待者；
 *         其它为错误码
 *
 * @note 给完成计数增加一个极大值（0x7FFFFFFF），唤醒所有当前
 *       等待者，并使之后调用等待接口的执行流也立即成功返回
 */
int vmm_completion_complete_all(vmm_completion_t *cmpl);

#endif /* __VMM_COMPLETION_H__ */
