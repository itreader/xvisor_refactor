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
 * @file vmm_notifier.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 通知器链（Notifier Chain）管理实现
 *
 * 本通知器链管理实现大量借鉴了 Linux 内核的 notifier 机制。
 *
 * Linux 的 notifier 实现参见：
 * <linux_source>/kernel/notifier.c
 *
 * Linux notifier 源代码基于 GPL 协议发布。
 */

#include <vmm_error.h>
#include <vmm_notifier.h>

/*
 *  通知器链核心例程
 */

/**
 * @brief          将通知器块按优先级插入链中
 *
 * @param[in,out]  nl 通知器链头指针的指针
 * @param[in]      n  待注册的通知器块指针
 *
 * @return         VMM_OK 表示成功
 */
static int notifier_chain_register(vmm_notifier_block_t **nl, vmm_notifier_block_t *n)
{
    while ((*nl) != NULL) {
        if (n->priority > (*nl)->priority) {
            break;
        }

        nl = &((*nl)->next);
    }

    n->next = *nl;
    *nl     = n;
    return VMM_OK;
}

/**
 * @brief          将通知器块按优先级插入链中（若已在链中则直接返回）
 *
 * @param[in,out]  nl 通知器链头指针的指针
 * @param[in]      n  待注册的通知器块指针
 *
 * @return         VMM_OK 表示成功（含已存在的场景）
 */
static int notifier_chain_cond_register(vmm_notifier_block_t **nl, vmm_notifier_block_t *n)
{
    while ((*nl) != NULL) {
        if ((*nl) == n) {
            return VMM_OK;
        }

        if (n->priority > (*nl)->priority) {
            break;
        }

        nl = &((*nl)->next);
    }

    n->next = *nl;
    *nl     = n;
    return VMM_OK;
}

/**
 * @brief          将通知器块从链中摘除
 *
 * @param[in,out]  nl 通知器链头指针的指针
 * @param[in]      n  待注销的通知器块指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_NOENT 表示不在链中
 */
static int notifier_chain_unregister(vmm_notifier_block_t **nl, vmm_notifier_block_t *n)
{
    while ((*nl) != NULL) {
        if ((*nl) == n) {
            *nl = n->next;
            return VMM_OK;
        }

        nl = &((*nl)->next);
    }

    return VMM_ERR_NOENT;
}

/**
 * @brief          依次调用通知器链上的通知器回调
 *
 * @param[in]      nl         通知器链头指针的指针
 * @param[in]      val        事件值
 * @param[in]      v          事件上下文指针
 * @param[in]      nr_to_call 最多调用的通知器数量（-1 表示不限）
 * @param[out]     nr_calls   实际调用的通知器数量（可为 NULL）
 *
 * @return         最后一个被调用回调的返回值（NOTIFY_*）
 *
 * @note           回调返回含 NOTIFY_STOP_MASK 标志时提前结束调用
 */
static int notifier_call_chain(vmm_notifier_block_t **nl, uint64_t val, void *v, int nr_to_call, int *nr_calls)
{
    int                   ret     = NOTIFY_DONE;
    vmm_notifier_block_t *nb      = NULL;
    vmm_notifier_block_t *next_nb = NULL;

    nb                            = *nl;

    while (nb && nr_to_call) {
        next_nb = nb->next;

        ret     = nb->notifier_call(nb, val, v);

        if (nr_calls != NULL) {
            (*nr_calls)++;
        }

        if ((ret & NOTIFY_STOP_MASK) == NOTIFY_STOP_MASK) {
            break;
        }

        nb = next_nb;
        nr_to_call--;
    }

    return ret;
}

/*
 *  原子通知器链例程
 */

/**
 * @brief          注册原子通知器
 *
 * @param[in]      nc 原子通知器链指针
 * @param[in]      n  待注册的通知器块指针
 *
 * @return         VMM_OK 表示成功
 *
 * @note           在自旋锁（关中断）保护下操作，回调中禁止睡眠
 */
int vmm_atomic_notifier_register(vmm_atomic_notifier_chain_t *nc, vmm_notifier_block_t *n)
{
    irq_flags_t flags;
    int         ret;

    vmm_spin_lock_irq_save(&nc->lock, flags);
    ret = notifier_chain_register(&nc->head, n);
    vmm_spin_unlock_irq_restore(&nc->lock, flags);

    return ret;
}

/**
 * @brief          注销原子通知器
 *
 * @param[in]      nc 原子通知器链指针
 * @param[in]      n  待注销的通知器块指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_NOENT 表示不在链中
 */
int vmm_atomic_notifier_unregister(vmm_atomic_notifier_chain_t *nc, vmm_notifier_block_t *n)
{
    irq_flags_t flags;
    int         ret;

    vmm_spin_lock_irq_save(&nc->lock, flags);
    ret = notifier_chain_unregister(&nc->head, n);
    vmm_spin_unlock_irq_restore(&nc->lock, flags);

    return ret;
}

/**
 * @brief          调用原子通知器链上的通知器（可限制数量）
 *
 * @param[in]      nc         原子通知器链指针
 * @param[in]      val        事件值
 * @param[in]      v          事件上下文指针
 * @param[in]      nr_to_call 最多调用的通知器数量（-1 表示不限）
 * @param[out]     nr_calls   实际调用的通知器数量（可为 NULL）
 *
 * @return         最后一个被调用回调的返回值（NOTIFY_*）
 */
int __vmm_atomic_notifier_call(vmm_atomic_notifier_chain_t *nc, uint64_t val, void *v, int nr_to_call, int *nr_calls)
{
    irq_flags_t flags;
    int         ret;

    vmm_spin_lock_irq_save(&nc->lock, flags);
    ret = notifier_call_chain(&nc->head, val, v, nr_to_call, nr_calls);
    vmm_spin_unlock_irq_restore(&nc->lock, flags);

    return ret;
}

/**
 * @brief          调用原子通知器链上的所有通知器
 *
 * @param[in]      nc  原子通知器链指针
 * @param[in]      val 事件值
 * @param[in]      v   事件上下文指针
 *
 * @return         最后一个被调用回调的返回值（NOTIFY_*）
 */
int vmm_atomic_notifier_call(vmm_atomic_notifier_chain_t *nc, uint64_t val, void *v)
{
    return __vmm_atomic_notifier_call(nc, val, v, -1, NULL);
}

/*
 *  阻塞通知器链例程
 */

/**
 * @brief          注册阻塞通知器
 *
 * @param[in]      nc 阻塞通知器链指针
 * @param[in]      n  待注册的通知器块指针
 *
 * @return         VMM_OK 表示成功
 *
 * @note           在信号量保护下操作，可在进程上下文中睡眠等待
 */
int vmm_blocking_notifier_register(vmm_blocking_notifier_chain_t *nc, vmm_notifier_block_t *n)
{
    int ret;

    vmm_semaphore_down(&nc->rwsem);
    ret = notifier_chain_register(&nc->head, n);
    vmm_semaphore_up(&nc->rwsem);

    return ret;
}

/**
 * @brief          注册阻塞通知器（若已在链中则直接返回）
 *
 * @param[in]      nc 阻塞通知器链指针
 * @param[in]      n  待注册的通知器块指针
 *
 * @return         VMM_OK 表示成功（含已存在的场景）
 */
int vmm_blocking_notifier_cond_register(vmm_blocking_notifier_chain_t *nc, vmm_notifier_block_t *n)
{
    int ret;

    vmm_semaphore_down(&nc->rwsem);
    ret = notifier_chain_cond_register(&nc->head, n);
    vmm_semaphore_up(&nc->rwsem);

    return ret;
}

/**
 * @brief          注销阻塞通知器
 *
 * @param[in]      nc 阻塞通知器链指针
 * @param[in]      n  待注销的通知器块指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_NOENT 表示不在链中
 */
int vmm_blocking_notifier_unregister(vmm_blocking_notifier_chain_t *nc, vmm_notifier_block_t *n)
{
    int ret;

    vmm_semaphore_down(&nc->rwsem);
    ret = notifier_chain_unregister(&nc->head, n);
    vmm_semaphore_up(&nc->rwsem);

    return ret;
}

/**
 * @brief          调用阻塞通知器链上的通知器（可限制数量）
 *
 * @param[in]      nc         阻塞通知器链指针
 * @param[in]      val        事件值
 * @param[in]      v          事件上下文指针
 * @param[in]      nr_to_call 最多调用的通知器数量（-1 表示不限）
 * @param[out]     nr_calls   实际调用的通知器数量（可为 NULL）
 *
 * @return         最后一个被调用回调的返回值（NOTIFY_*）
 */
int __vmm_blocking_notifier_call(vmm_blocking_notifier_chain_t *nc, uint64_t val, void *v, int nr_to_call, int *nr_calls)
{
    int ret = NOTIFY_DONE;

    vmm_semaphore_down(&nc->rwsem);
    ret = notifier_call_chain(&nc->head, val, v, nr_to_call, nr_calls);
    vmm_semaphore_up(&nc->rwsem);

    return ret;
}

/**
 * @brief          调用阻塞通知器链上的所有通知器
 *
 * @param[in]      nc  阻塞通知器链指针
 * @param[in]      val 事件值
 * @param[in]      v   事件上下文指针
 *
 * @return         最后一个被调用回调的返回值（NOTIFY_*）
 */
int vmm_blocking_notifier_call(vmm_blocking_notifier_chain_t *nc, uint64_t val, void *v)
{
    return __vmm_blocking_notifier_call(nc, val, v, -1, NULL);
}

/*
 *  原始通知器链例程
 */

/**
 * @brief          注册原始通知器
 *
 * @param[in]      nc 原始通知器链指针
 * @param[in]      n  待注册的通知器块指针
 *
 * @return         VMM_OK 表示成功
 *
 * @note           调用者自行负责并发保护
 */
int vmm_raw_notifier_register(struct vmm_raw_notifier_chain *nc, vmm_notifier_block_t *n)
{
    return notifier_chain_register(&nc->head, n);
}

/**
 * @brief          注销原始通知器
 *
 * @param[in]      nc 原始通知器链指针
 * @param[in]      n  待注销的通知器块指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_NOENT 表示不在链中
 */
int vmm_raw_notifier_unregister(struct vmm_raw_notifier_chain *nc, vmm_notifier_block_t *n)
{
    return notifier_chain_unregister(&nc->head, n);
}

/**
 * @brief          调用原始通知器链上的通知器（可限制数量）
 *
 * @param[in]      nc         原始通知器链指针
 * @param[in]      val        事件值
 * @param[in]      v          事件上下文指针
 * @param[in]      nr_to_call 最多调用的通知器数量（-1 表示不限）
 * @param[out]     nr_calls   实际调用的通知器数量（可为 NULL）
 *
 * @return         最后一个被调用回调的返回值（NOTIFY_*）
 */
int __vmm_raw_notifier_call(struct vmm_raw_notifier_chain *nc, uint64_t val, void *v, int nr_to_call, int *nr_calls)
{
    return notifier_call_chain(&nc->head, val, v, nr_to_call, nr_calls);
}

/**
 * @brief          调用原始通知器链上的所有通知器
 *
 * @param[in]      nc  原始通知器链指针
 * @param[in]      val 事件值
 * @param[in]      v   事件上下文指针
 *
 * @return         最后一个被调用回调的返回值（NOTIFY_*）
 */
int vmm_raw_notifier_call(struct vmm_raw_notifier_chain *nc, uint64_t val, void *v)
{
    return __vmm_raw_notifier_call(nc, val, v, -1, NULL);
}
