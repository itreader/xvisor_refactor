/**
 * Copyright (c) 2011 Anup Patel.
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
 * @file vmm_waitqueue.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 等待队列（Wait Queue）接口
 *
 * @details 等待队列让当前 VCPU 在某个事件上阻塞，并由其它上下文
 *          唤醒。内部接口（以 __ 开头）要求调用者已持有队列锁，
 *          外部接口会自动加锁。
 */

#ifndef __VMM_WAITQUEUE_H__
#define __VMM_WAITQUEUE_H__

#include <libs/list.h>
#include <vmm_manager.h>
#include <vmm_scheduler.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

/**
 * @brief 等待队列
 */
typedef struct vmm_wait_queue {
    vmm_spinlock_t lock;       /**< 保护等待队列的自旋锁 */
    double_list_t  vcpu_list;  /**< 等待中的 VCPU 链表（节点为 vmm_vcpu_t.wait_queue_head） */
    uint32_t       vcpu_count; /**< 当前等待者数量 */
    void *private;             /**< 私有数据，由使用方解释（通常是所属同步对象指针） */
} vmm_wait_queue_t;

/**
 * @brief 初始化等待队列
 *
 * @param __wq 等待队列指针
 * @param __p 私有数据指针
 */
#define INIT_WAITQUEUE(__wq, __p)                                                                                                                    \
    do {                                                                                                                                             \
        INIT_SPIN_LOCK(&((__wq)->lock));                                                                                                             \
        INIT_LIST_HEAD(&((__wq)->vcpu_list));                                                                                                        \
        (__wq)->vcpu_count = 0;                                                                                                                      \
        (__wq)->private    = (__p);                                                                                                                  \
    } while (0);

/**
 * @brief 等待队列静态初始化器
 *
 * @param __wq 等待队列变量名
 * @param __p 私有数据指针
 */
#define __WAITQUEUE_INITIALIZER(__wq, __p)                                                                                                           \
    {                                                                                                                                                \
        .lock = __SPINLOCK_INITIALIZER((__wq).lock), .vcpu_list = {&(__wq).vcpu_list, &(__wq).vcpu_list}, .vcpu_count = 0, .private = (__p),         \
    }

/**
 * @brief 定义并初始化等待队列变量
 *
 * @param __n 等待队列变量名
 * @param __p 私有数据指针
 */
#define DECLARE_WAITQUEUE(__n, __p) vmm_wait_queue_t __n = __WAITQUEUE_INITIALIZER(__n, __p)

/**
 * @brief 在当前 VCPU 上休眠，直至被唤醒或超时（内部接口）
 *
 * 把当前 VCPU 加入等待队列并切换为暂停状态；timeout_nsecs 非 NULL
 * 时创建一次性定时器事件用于超时唤醒。调用者必须持有
 * wait_queue->lock，且必须处于孤儿（orphan）上下文。
 *
 * @param wait_queue 等待队列指针
 * @param timeout_nsecs 超时时间指针，单位纳秒：输入为相对超时时间
 *                      （为 0 时立即返回 VMM_ERR_TIMEDOUT），成功返回
 *                      时更新为剩余时间（已超时为 0）；为 NULL 时无限
 *                      期等待
 * @return VMM_OK 表示被正常唤醒；VMM_ERR_TIMEDOUT 表示已超时；
 *         其它为调度器状态切换错误码
 */
int __vmm_waitqueue_sleep(vmm_wait_queue_t *wait_queue, uint64_t *timeout_nsecs);

/**
 * @brief 唤醒等待队列中的首个等待者（内部接口）
 *
 * 调用者必须持有 wait_queue->lock。
 *
 * @param wait_queue 等待队列指针
 * @return VMM_OK 表示成功；VMM_ERR_NOENT 表示队列为空；其它为错误码
 */
int __vmm_waitqueue_wakefirst(vmm_wait_queue_t *wait_queue);

/**
 * @brief 唤醒等待队列中的所有等待者（内部接口）
 *
 * 调用者必须持有 wait_queue->lock。
 *
 * @param wait_queue 等待队列指针
 * @return VMM_OK 表示成功；VMM_ERR_NOENT 表示队列为空；其它为错误码
 */
int __vmm_waitqueue_wakeall(vmm_wait_queue_t *wait_queue);

/**
 * @brief 获取等待队列中的等待者数量
 *
 * @param wait_queue 等待队列指针
 * @return 当前等待的 VCPU 数量
 */
uint32_t vmm_waitqueue_count(vmm_wait_queue_t *wait_queue);

/**
 * @brief 在等待队列上无限期休眠，直至被唤醒
 *
 * 进入前自动加锁；调用者必须处于孤儿（orphan）上下文。
 *
 * @param wait_queue 等待队列指针
 * @return VMM_OK 表示成功；其它为错误码
 */
int vmm_waitqueue_sleep(vmm_wait_queue_t *wait_queue);

/**
 * @brief 在等待队列上休眠，直至被唤醒或超时
 *
 * 进入前自动加锁；调用者必须处于孤儿（orphan）上下文。
 *
 * @param wait_queue 等待队列指针
 * @param timeout_usecs 超时时间指针，单位纳秒：输入为相对超时时间，
 *                      成功返回时更新为剩余时间（已超时为 0）；为 NULL
 *                      时无限期等待
 * @return VMM_OK 表示被正常唤醒；VMM_ERR_TIMEDOUT 表示已超时；
 *         其它为错误码
 */
int vmm_waitqueue_sleep_timeout(vmm_wait_queue_t *wait_queue, uint64_t *timeout_usecs);

/**
 * @brief 唤醒等待队列上的指定 VCPU
 *
 * @param vcpu 待唤醒的 VCPU 指针
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 vcpu 为 NULL、属于普通
 *         （非孤儿）VCPU 或不在等待队列中；其它为调度器状态切换错误码
 */
int vmm_waitqueue_wake(vmm_vcpu_t *vcpu);

/**
 * @brief 强制将 VCPU 从其所在的等待队列中移除
 *
 * @param vcpu 目标 VCPU 指针
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 VCPU 不在等待队列中
 */
int vmm_waitqueue_forced_remove(vmm_vcpu_t *vcpu);

/**
 * @brief 唤醒等待队列中的首个等待者
 *
 * 进入前自动加锁。
 *
 * @param wait_queue 等待队列指针
 * @return VMM_OK 表示成功；VMM_ERR_NOENT 表示队列为空；其它为错误码
 */
int vmm_waitqueue_wakefirst(vmm_wait_queue_t *wait_queue);

/**
 * @brief 唤醒等待队列中的所有等待者
 *
 * 进入前自动加锁。
 *
 * @param wait_queue 等待队列指针
 * @return VMM_OK 表示成功；VMM_ERR_NOENT 表示队列为空；其它为错误码
 */
int vmm_waitqueue_wakeall(vmm_wait_queue_t *wait_queue);

/**
 * @brief 等待指定条件成立后继续执行
 *
 * 每次被唤醒后重新求值 condition，直至其非 0；当前必须处于孤儿
 * （orphan）上下文，否则触发 BUG_ON。
 *
 * @param wait_queue 等待队列指针
 * @param condition 等待事件对应的 C 表达式
 */
#define vmm_waitqueue_sleep_event(wait_queue, condition)                                                                                             \
    do {                                                                                                                                             \
        BUG_ON(!vmm_scheduler_orphan_context());                                                                                                     \
        for (;;) {                                                                                                                                   \
            if (condition)                                                                                                                           \
                break;                                                                                                                               \
            vmm_waitqueue_sleep_timeout((wait_queue), NULL);                                                                                         \
        }                                                                                                                                            \
    } while (0)

/**
 * @brief 等待指定条件成立或超时后继续执行
 *
 * 每次被唤醒后重新求值 condition 并更新剩余超时时间；条件成立或
 * 超时时间归零时结束等待。
 *
 * @param wait_queue 等待队列指针
 * @param condition 等待事件对应的 C 表达式
 * @param timeout 超时时间指针，单位纳秒：输入为相对超时时间，返回时
 *                更新为剩余时间（超时为 0）；不能为 NULL
 */
#define vmm_waitqueue_sleep_event_timeout(wait_queue, condition, timeout)                                                                            \
    do {                                                                                                                                             \
        uint64_t _tout = *(timeout);                                                                                                                 \
        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (;;) {                                                                                                                                   \
            if (condition)                                                                                                                           \
                break;                                                                                                                               \
            vmm_waitqueue_sleep_timeout((wait_queue), &_tout);                                                                                       \
            *(timeout) = _tout;                                                                                                                      \
            if (!_tout)                                                                                                                              \
                break;                                                                                                                               \
        }                                                                                                                                            \
        *(timeout) = _tout;                                                                                                                          \
    } while (0)

#endif /* __VMM_WAITQUEUE_H__ */
