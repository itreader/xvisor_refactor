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
 * @file vmm_mutex.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 互斥锁（Mutex）接口
 *
 * @details 互斥锁基于等待队列实现，支持 POSIX 风格递归持有：同一
 *          VCPU 可多次加锁，每次加锁都需对应一次解锁。锁按 VCPU
 *          记录持有关系，VCPU 销毁时可自动释放。
 */

#ifndef __VMM_MUTEX_H__
#define __VMM_MUTEX_H__

#include <vmm_types.h>
#include <vmm_waitqueue.h>

/**
 * @brief 互斥锁
 */
typedef struct vmm_mutex {
    uint32_t            lock;       /**< 加锁计数：0 表示未加锁，大于 0 表示递归持有次数 */
    vmm_vcpu_resource_t res;        /**< VCPU 资源条目，用于 VCPU 销毁时自动释放锁 */
    vmm_vcpu_t         *owner;      /**< 当前持有者，未持有时为 NULL */
    vmm_wait_queue_t    wait_queue; /**< 等待获取锁的 VCPU 等待队列 */
} vmm_mutex_t;

/**
 * @brief VCPU 资源清理回调：释放该 VCPU 持有的互斥锁
 *
 * 若 vcpu 正是锁的持有者，则清零加锁计数与持有者，并唤醒所有
 * 等待者，供 VCPU 销毁流程调用。
 *
 * @param vcpu 即将清理的 VCPU
 * @param vcpu_res 指向互斥锁内嵌 res 成员的资源条目
 */
void __vmm_mutex_cleanup(vmm_vcpu_t *vcpu, vmm_vcpu_resource_t *vcpu_res);

/**
 * @brief 初始化互斥锁
 *
 * @param __mut 互斥锁指针
 */
#define INIT_MUTEX(__mut)                                                                                                                            \
    do {                                                                                                                                             \
        (__mut)->lock        = 0;                                                                                                                    \
        (__mut)->res.name    = "vmm_mutex";                                                                                                          \
        (__mut)->res.cleanup = __vmm_mutex_cleanup;                                                                                                  \
        (__mut)->owner       = NULL;                                                                                                                 \
        INIT_WAITQUEUE(&(__mut)->wait_queue, (__mut));                                                                                               \
    } while (0)

/**
 * @brief 互斥锁静态初始化器
 *
 * @param __mut 互斥锁变量名
 */
#define __MUTEX_INITIALIZER(__mut)                                                                                                                   \
    {                                                                                                                                                \
        .lock = 0, .res = {.name = "vmm_mutex", .cleanup = __vmm_mutex_cleanup}, .owner = NULL,                                                      \
        .wait_queue = __WAITQUEUE_INITIALIZER((__mut).wait_queue, &(__mut)),                                                                         \
    }

/**
 * @brief 定义并初始化一个互斥锁变量
 *
 * @param __mut 互斥锁变量名
 */
#define DEFINE_MUTEX(__mut) vmm_mutex_t __mut = __MUTEX_INITIALIZER(__mut)

/**
 * @brief 检查互斥锁是否可用
 *
 * @param mut 互斥锁指针
 * @return 未被任何 VCPU 持有返回 TRUE，否则返回 FALSE
 */
bool vmm_mutex_avail(vmm_mutex_t *mut);

/**
 * @brief 获取互斥锁的持有者
 *
 * @param mut 互斥锁指针
 * @return 当前持有者的 VCPU 指针；锁未被持有时返回 NULL
 */
vmm_vcpu_t *vmm_mutex_owner(vmm_mutex_t *mut);

/**
 * @brief 释放互斥锁
 *
 * 递减当前 VCPU 的加锁计数；计数归零时清除持有者、移除 VCPU
 * 资源并唤醒首个等待者。调用者必须处于孤儿（orphan）上下文。
 *
 * @param mut 互斥锁指针
 * @return VMM_OK 表示成功；VMM_ERR_INVALID 表示当前 VCPU 并非持有者
 */
int vmm_mutex_unlock(vmm_mutex_t *mut);

/**
 * @brief 尝试获取互斥锁（非阻塞）
 *
 * 锁空闲时立即获取；若当前 VCPU 已持有则增加递归计数（POSIX
 * 语义）；否则立即返回失败。
 *
 * @param mut 互斥锁指针
 * @return 获取成功返回 1；锁被其它 VCPU 持有返回 0
 */
int vmm_mutex_trylock(vmm_mutex_t *mut);

/**
 * @brief 获取互斥锁
 *
 * 锁被其它 VCPU 持有时阻塞等待；同一 VCPU 重复获取只增加递归
 * 计数。调用者必须处于孤儿（orphan）上下文。
 *
 * @param mut 互斥锁指针
 * @return VMM_OK 表示成功；其它为错误码
 */
int vmm_mutex_lock(vmm_mutex_t *mut);

/**
 * @brief 带超时获取互斥锁
 *
 * @param mut 互斥锁指针
 * @param timeout 超时时间指针，单位纳秒：输入为相对超时时间，
 *                成功返回时更新为剩余时间，超时时为 0；为 NULL 时
 *                无限期等待
 * @return VMM_OK 表示成功；VMM_ERR_TIMEDOUT 表示超时；其它为错误码
 */
int vmm_mutex_lock_timeout(vmm_mutex_t *mut, uint64_t *timeout);

#endif /* __VMM_MUTEX_H__ */
