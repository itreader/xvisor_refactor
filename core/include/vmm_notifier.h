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
 * @file vmm_notifier.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 通知器链管理接口
 *
 * @details 通知器链机制大量借鉴 Linux 内核的 notifier 实现，Linux
 *          接口参见 <linux_source>/include/linux/notifier.h，
 *          Linux notifier 源代码基于 GPL 协议发布。
 */

#ifndef __VMM_NOTIFIER_H__
#define __VMM_NOTIFIER_H__

#include <vmm_semaphore.h>
#include <vmm_spinlocks.h>
#include <vmm_types.h>

/*
 * 通知器链分为三种类型：
 *
 *  原子通知器链：链上回调在中断/原子上下文运行，回调中不允许睡眠。
 *  阻塞通知器链：链上回调在进程上下文运行，回调中允许睡眠。
 *  原始通知器链：对回调、注册和注销均无限制，所有锁定与保护
 *      必须由调用者自行提供。
 *
 * vmm_atomic_notifier_register() 可在原子上下文中调用，而
 * vmm_blocking_notifier_register() 必须在进程上下文中调用；对应的
 * _unregister() 例程要求相同。
 *
 * vmm_atomic_notifier_unregister() 与
 * vmm_blocking_notifier_unregister() 不得在通知器调用链内部调用。
 */

/**
 * @brief 通知器块，挂入通知器链的回调节点
 *
 * @details 按 priority 决定在链中的位置，数值越大越先被调用；同一个
 *          通知器块可以同时挂入多个通知器链。
 */
struct vmm_notifier_block {
    int (*notifier_call)(
        struct vmm_notifier_block *, uint64_t, void *); /**< 通知回调，参数依次为通知器块、事件值和事件上下文指针；返回 NOTIFY_* 值 */
    struct vmm_notifier_block *next;                    /**< 链中的下一个通知器块 */
    int                        priority;                /**< 优先级，数值越大越先被调用 */
};

typedef struct vmm_notifier_block vmm_notifier_block_t;

/** @name 通知器回调的返回值
 * @{
 */
#define NOTIFY_DONE      0x0000                         /**< 对该通知不感兴趣或未处理 */
#define NOTIFY_OK        0x0001                         /**< 已成功处理 */
#define NOTIFY_STOP_MASK 0x8000                         /**< 停止标志位掩码，置位时终止后续调用 */
#define NOTIFY_BAD       (NOTIFY_STOP_MASK | 0x0002)    /**< 否决该操作并停止后续调用 */
#define NOTIFY_STOP      (NOTIFY_OK | NOTIFY_STOP_MASK) /**< 成功处理并停止后续调用 */

/** @} */

/**
 * @brief 将 errno 值封装为通知器返回值
 *
 * @param err errno 值（通常为负值），0 表示成功
 * @return 通知器返回值；成功为 NOTIFY_OK，失败值带停止标志
 */
static inline int vmm_notifier_from_errno(int err)
{
    if (err) {
        return NOTIFY_STOP_MASK | (NOTIFY_OK - err);
    }

    return NOTIFY_OK;
}

/**
 * @brief 从通知器返回值中还原 errno 值
 *
 * @param ret 通知器返回值
 * @return 还原出的 errno 值；非错误返回值返回 0
 */
static inline int vmm_notifier_to_errno(int ret)
{
    ret &= ~NOTIFY_STOP_MASK;
    return ret > NOTIFY_OK ? NOTIFY_OK - ret : 0;
}

/**
 * @brief 原子通知器链
 *
 * @details 使用自旋锁（关中断）保护链表的插入、删除与遍历；链上的
 *          回调在原子上下文中执行，不得睡眠。
 */
typedef struct vmm_atomic_notifier_chain {
    vmm_spinlock_t        lock; /**< 保护通知器链的自旋锁（关中断） */
    vmm_notifier_block_t *head; /**< 通知器块链表头 */
} vmm_atomic_notifier_chain_t;

/** @name 原子通知器链初始化
 *  @{ */
/** @brief 初始化原子通知器链（链指针方式） */
#define ATOMIC_INIT_NOTIFIER_CHAIN(name)                                                                                                             \
    do {                                                                                                                                             \
        INIT_SPIN_LOCK(&(name)->lock);                                                                                                               \
        (name)->head = NULL;                                                                                                                         \
    } while (0)
/** @brief 原子通知器链的静态初始化器 */
#define ATOMIC_NOTIFIER_INIT(name)                                                                                                                   \
    {                                                                                                                                                \
        .lock = __SPINLOCK_INITIALIZER(name.lock), .head = NULL                                                                                      \
    }
/** @brief 定义并静态初始化原子通知器链变量 */
#define ATOMIC_NOTIFIER_CHAIN(name) vmm_atomic_notifier_chain_t name = ATOMIC_NOTIFIER_INIT(name)
/** @} */

/**
 * @brief 注册原子通知器
 *
 * @param nc 原子通知器链指针
 * @param nb 待注册的通知器块指针
 * @return 始终返回 VMM_OK
 *
 * @note 注册操作在自旋锁（关中断）保护下完成，可在原子上下文中调用
 */
int vmm_atomic_notifier_register(vmm_atomic_notifier_chain_t *nc, vmm_notifier_block_t *nb);

/**
 * @brief 注销原子通知器
 *
 * @param nc 原子通知器链指针
 * @param nb 待注销的通知器块指针
 * @return 成功返回 VMM_OK；通知器块不在链中返回 VMM_ERR_NOENT
 *
 * @note 不得在通知器调用链内部调用
 */
int vmm_atomic_notifier_unregister(vmm_atomic_notifier_chain_t *nc, vmm_notifier_block_t *nb);

/**
 * @brief 调用原子通知器链上的通知器（可限制数量）
 *
 * @param nc 原子通知器链指针
 * @param val 事件值
 * @param v 事件上下文指针
 * @param nr_to_call 最多调用的通知器数量，-1 表示不限制
 * @param nr_calls 指向调用计数的指针，调用前须由调用者初始化，每调用
 *                 一个回调递增一次，可为 NULL
 * @return 最后一个被调用回调的返回值（NOTIFY_*）；未调用任何回调时返回 NOTIFY_DONE
 *
 * @note 回调返回包含 NOTIFY_STOP_MASK 时提前结束调用
 */
int __vmm_atomic_notifier_call(vmm_atomic_notifier_chain_t *nc, uint64_t val, void *v, int nr_to_call, int *nr_calls);

/**
 * @brief 调用原子通知器链上的所有通知器
 *
 * @param nc 原子通知器链指针
 * @param val 事件值
 * @param v 事件上下文指针
 * @return 最后一个被调用回调的返回值（NOTIFY_*）；链为空或未调用任何回调时返回 NOTIFY_DONE
 */
int vmm_atomic_notifier_call(vmm_atomic_notifier_chain_t *nc, uint64_t val, void *v);

/**
 * @brief 阻塞通知器链
 *
 * @details 使用信号量保护链表；链上的回调在进程上下文中执行，允许睡眠。
 */
typedef struct vmm_blocking_notifier_chain {
    vmm_semaphore_t       rwsem; /**< 保护通知器链的信号量（初值为 1） */
    vmm_notifier_block_t *head;  /**< 通知器块链表头 */
} vmm_blocking_notifier_chain_t;

/** @name 阻塞通知器链初始化
 *  @{ */
/** @brief 初始化阻塞通知器链（链指针方式） */
#define BLOCKING_INIT_NOTIFIER_CHAIN(name)                                                                                                           \
    do {                                                                                                                                             \
        INIT_SEMAPHORE(&(name)->rwsem, 1, 1);                                                                                                        \
        (name)->head = NULL;                                                                                                                         \
    } while (0)
/** @brief 阻塞通知器链的静态初始化器 */
#define BLOCKING_NOTIFIER_INIT(name)                                                                                                                 \
    {                                                                                                                                                \
        .rwsem = __SEMAPHORE_INITIALIZER((name).rwsem, 1, 1), .head = NULL                                                                           \
    }
/** @brief 定义并静态初始化阻塞通知器链变量 */
#define BLOCKING_NOTIFIER_CHAIN(name) vmm_blocking_notifier_chain_t name = BLOCKING_NOTIFIER_INIT(name)
/** @} */

/**
 * @brief 注册阻塞通知器
 *
 * @param nc 阻塞通知器链指针
 * @param nb 待注册的通知器块指针
 * @return 始终返回 VMM_OK
 *
 * @note 注册操作在信号量保护下完成，必须在进程上下文中调用
 */
int vmm_blocking_notifier_register(vmm_blocking_notifier_chain_t *nc, vmm_notifier_block_t *nb);

/**
 * @brief 仅当通知器块不在链中时注册阻塞通知器
 *
 * @param nc 阻塞通知器链指针
 * @param nb 待注册的通知器块指针
 * @return 始终返回 VMM_OK；通知器块已存在时不重复注册
 *
 * @note 在信号量保护下完成，必须在进程上下文中调用
 */
int vmm_blocking_notifier_cond_register(vmm_blocking_notifier_chain_t *nc, vmm_notifier_block_t *nb);

/**
 * @brief 注销阻塞通知器
 *
 * @param nc 阻塞通知器链指针
 * @param nb 待注销的通知器块指针
 * @return 成功返回 VMM_OK；通知器块不在链中返回 VMM_ERR_NOENT
 *
 * @note 不得在通知器调用链内部调用
 */
int vmm_blocking_notifier_unregister(vmm_blocking_notifier_chain_t *nc, vmm_notifier_block_t *nb);

/**
 * @brief 调用阻塞通知器链上的通知器（可限制数量）
 *
 * @param nc 阻塞通知器链指针
 * @param val 事件值
 * @param v 事件上下文指针
 * @param nr_to_call 最多调用的通知器数量，-1 表示不限制
 * @param nr_calls 指向调用计数的指针，调用前须由调用者初始化，每调用
 *                 一个回调递增一次，可为 NULL
 * @return 最后一个被调用回调的返回值（NOTIFY_*）；未调用任何回调时返回 NOTIFY_DONE
 *
 * @note 在信号量保护下调用，回调中允许睡眠；回调返回包含
 *       NOTIFY_STOP_MASK 时提前结束调用
 */
int __vmm_blocking_notifier_call(vmm_blocking_notifier_chain_t *nc, uint64_t val, void *v, int nr_to_call, int *nr_calls);

/**
 * @brief 调用阻塞通知器链上的所有通知器
 *
 * @param nh 阻塞通知器链指针
 * @param val 事件值
 * @param v 事件上下文指针
 * @return 最后一个被调用回调的返回值（NOTIFY_*）；链为空或未调用任何回调时返回 NOTIFY_DONE
 */
int vmm_blocking_notifier_call(vmm_blocking_notifier_chain_t *nh, uint64_t val, void *v);

/**
 * @brief 原始通知器链（无内建锁保护）
 *
 * @details 注册、注销和调用均不加锁，所有并发保护由调用者负责。
 */
struct vmm_raw_notifier_chain {
    vmm_notifier_block_t *head; /**< 通知器块链表头 */
};

/** @name 原始通知器链初始化
 *  @{ */
/** @brief 初始化原始通知器链（链指针方式） */
#define RAW_INIT_NOTIFIER_CHAIN(name)                                                                                                                \
    do {                                                                                                                                             \
        (name)->head = NULL;                                                                                                                         \
    } while (0)
/** @brief 原始通知器链的静态初始化器 */
#define RAW_NOTIFIER_INIT(name)                                                                                                                      \
    {                                                                                                                                                \
        .head = NULL                                                                                                                                 \
    }
/** @brief 定义并静态初始化原始通知器链变量 */
#define RAW_NOTIFIER_CHAIN(name) struct vmm_raw_notifier_chain name = RAW_NOTIFIER_INIT(name)
/** @} */

/**
 * @brief 注册原始通知器
 *
 * @param nc 原始通知器链指针
 * @param nb 待注册的通知器块指针
 * @return 始终返回 VMM_OK
 *
 * @note 无内建锁保护，调用者需自行提供并发保护
 */
int vmm_raw_notifier_register(struct vmm_raw_notifier_chain *nc, vmm_notifier_block_t *nb);

/**
 * @brief 注销原始通知器
 *
 * @param nc 原始通知器链指针
 * @param nb 待注销的通知器块指针
 * @return 成功返回 VMM_OK；通知器块不在链中返回 VMM_ERR_NOENT
 */
int vmm_raw_notifier_unregister(struct vmm_raw_notifier_chain *nc, vmm_notifier_block_t *nb);

/**
 * @brief 调用原始通知器链上的通知器（可限制数量，无锁保护）
 *
 * @param nc 原始通知器链指针
 * @param val 事件值
 * @param v 事件上下文指针
 * @param nr_to_call 最多调用的通知器数量，-1 表示不限制
 * @param nr_calls 指向调用计数的指针，调用前须由调用者初始化，每调用
 *                 一个回调递增一次，可为 NULL
 * @return 最后一个被调用回调的返回值（NOTIFY_*）；未调用任何回调时返回 NOTIFY_DONE
 */
int __vmm_raw_notifier_call(struct vmm_raw_notifier_chain *nc, uint64_t val, void *v, int nr_to_call, int *nr_calls);

/**
 * @brief 调用原始通知器链上的所有通知器（无锁保护）
 *
 * @param nc 原始通知器链指针
 * @param val 事件值
 * @param v 事件上下文指针
 * @return 最后一个被调用回调的返回值（NOTIFY_*）；链为空或未调用任何回调时返回 NOTIFY_DONE
 */
int vmm_raw_notifier_call(struct vmm_raw_notifier_chain *nc, uint64_t val, void *v);

#endif /* __VMM_NOTIFIER_H__ */
