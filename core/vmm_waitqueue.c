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
 * @file vmm_waitqueue.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 等待队列（Wait Queue）实现
 */

#include <arch_cpu_irq.h>
#include <vmm_error.h>
#include <vmm_timer.h>
#include <vmm_waitqueue.h>

/**
 * @brief          获取等待队列上的等待者数量
 *
 * @param[in]      wait_queue 等待队列指针
 *
 * @return         当前等待者（VCPU）数量
 */
uint32_t vmm_waitqueue_count(vmm_wait_queue_t *wait_queue)
{
    BUG_ON(!wait_queue);

    return wait_queue->vcpu_count;
}

/**
 * @brief 等待队列私有结构，保存所属等待队列与唤醒定时器事件
 */
struct vmm_waitqueue_priv {
    vmm_wait_queue_t  *wait_queue; /**< 所属等待队列 */
    vmm_timer_event_t *ev;         /**< 唤醒定时器事件（仅带超时等待时创建） */
};

/**
 * @brief          等待超时的定时器事件回调
 *
 * @param[in]      event 定时器事件（private 字段保存待唤醒的 VCPU）
 *
 * @note           超出等待时间后由定时器上下文触发，唤醒处于等待的 VCPU
 */
static void waitqueue_timeout(vmm_timer_event_t *event)
{
    vmm_vcpu_t *vcpu = event->private;

    vmm_waitqueue_wake(vcpu);
}

/**
 * @brief          VCPU 清理回调：将 VCPU 从等待队列中移除
 *
 * @param[in]      vcpu 待清理的 VCPU 指针
 *
 * @note           调用者必须持有 wait_queue->lock；
 *                 停止超时定时器、移出队列并递减等待计数，
 *                 清理后将 wait_queue_cleanup 置空以保证只执行一次
 */
static void waitqueue_cleanup(vmm_vcpu_t *vcpu)
{
    vmm_wait_queue_t          *wait_queue;
    vmm_timer_event_t         *ev;
    struct vmm_waitqueue_priv *p = vcpu->wait_queue_private;

    /* 合法性检查 */
    if (!p || !p->wait_queue) {
        return;
    }

    wait_queue = p->wait_queue;
    ev         = p->ev;

    /* Stop timer event if started */
    if (ev != NULL) {
        vmm_timer_event_stop(ev);
    }

    /* Remove VCPU from waitqueue */
    list_del_init(&vcpu->wait_queue_head);

    /* Decrement VCPU count in waitqueue */
    if (wait_queue->vcpu_count != 0U) {
        wait_queue->vcpu_count--;
    }

    /* Clear waitqueue cleanup callback so that it's called only once */
    vcpu->wait_queue_cleanup = NULL;
}

/**
 * @brief          在当前 VCPU 上休眠等待，直至被唤醒或超时
 *
 * @param[in]      wait_queue    等待队列指针
 * @param[in,out]  timeout_nsecs 超时时间指针，单位纳秒：
 *                               输入为相对超时时间（为 0 时立即返回 VMM_ERR_TIMEDOUT）；
 *                               成功返回时被更新为剩余时间，已超时则置为 0；
 *                               NULL 表示无限期等待
 *
 * @return         VMM_OK 表示成功；VMM_ERR_TIMEDOUT 表示已超时；其它为错误码
 *
 * @note           调用者必须持有 wait_queue->lock；本函数须在孤儿（orphan）
 *                 上下文中调用；超时由内部定时器事件触发（到期回调唤醒 VCPU）
 */
int __vmm_waitqueue_sleep(vmm_wait_queue_t *wait_queue, uint64_t *timeout_nsecs)
{
    int                       rc     = VMM_OK;
    uint64_t                  now    = 0;
    uint64_t                  expiry = 0;
    vmm_vcpu_t               *vcpu;
    vmm_timer_event_t         wake_event;
    struct vmm_waitqueue_priv p = {.wait_queue = wait_queue, .ev = NULL};

    /* 合法性检查 */
    BUG_ON(!wait_queue);
    BUG_ON(!vmm_scheduler_orphan_context());

    if (timeout_nsecs && (*timeout_nsecs == 0)) {
        return VMM_ERR_TIMEDOUT;
    }

    /* 获取当前 VCPU */
    vcpu                     = vmm_scheduler_current_vcpu();

    /* 更新 VCPU 的等待队列上下文 */
    vcpu->wait_queue_lock    = &wait_queue->lock;
    vcpu->wait_queue_private = &p;

    /* 将 VCPU 加入等待队列 */
    list_add_tail(&vcpu->wait_queue_head, &wait_queue->vcpu_list);

    /* 递增等待队列的 VCPU 计数 */
    wait_queue->vcpu_count++;

    /* 需要超时时创建定时器事件 */
    if (timeout_nsecs != NULL) {
        INIT_TIMER_EVENT(&wake_event, &waitqueue_timeout, vcpu);
        p.ev = &wake_event;
        vmm_timer_event_start2(&wake_event, *timeout_nsecs, &expiry);
    }

    /* 设置等待队列清理回调 */
    vcpu->wait_queue_cleanup = waitqueue_cleanup;

    /* 尝试暂停 VCPU */
    rc                       = vmm_scheduler_state_change(vcpu, VMM_VCPU_STATE_PAUSED);

    /* 清除 VCPU 的等待队列上下文 */
    vcpu->wait_queue_lock    = NULL;
    vcpu->wait_queue_private = NULL;

    /* VCPU 成功唤醒 */
    if (rc == VMM_OK) {
        /* 若使用了超时，更新剩余时间与错误码 */
        if (timeout_nsecs != NULL) {
            now            = vmm_timer_timestamp();
            *timeout_nsecs = (now > expiry) ? 0 : (expiry - now);

            if (*timeout_nsecs == 0) {
                rc = VMM_ERR_TIMEDOUT;
            }
        }
    }

    return rc;
}

/**
 * @brief          在等待队列上无限期休眠，直至被唤醒
 *
 * @param[in]      wait_queue 等待队列指针
 *
 * @return         VMM_OK 表示成功；其它为错误码
 *
 * @note           须在孤儿（orphan）上下文中调用；进入前自动加锁
 */
int vmm_waitqueue_sleep(vmm_wait_queue_t *wait_queue)
{
    int rc;

    /* 合法性检查 */
    BUG_ON(!wait_queue);

    /* 加锁等待队列 */
    vmm_spin_lock_irq(&wait_queue->lock);

    /* 无超时地休眠 VCPU */
    rc = __vmm_waitqueue_sleep(wait_queue, NULL);

    /* 解锁等待队列 */
    vmm_spin_unlock_irq(&wait_queue->lock);

    return rc;
}

/**
 * @brief          在等待队列上休眠，直至被唤醒或超时
 *
 * @param[in]      wait_queue    等待队列指针
 * @param[in,out]  timeout_usecs 超时时间指针，单位纳秒：
 *                               输入为相对超时时间（为 0 时立即返回 VMM_ERR_TIMEDOUT）；
 *                               成功返回时被更新为剩余时间，已超时则置为 0
 *
 * @return         VMM_OK 表示成功；VMM_ERR_TIMEDOUT 表示已超时；其它为错误码
 *
 * @note           须在孤儿（orphan）上下文中调用；进入前自动加锁
 */
int vmm_waitqueue_sleep_timeout(vmm_wait_queue_t *wait_queue, uint64_t *timeout_usecs)
{
    int rc;

    /* 合法性检查 */
    BUG_ON(!wait_queue);

    /* 加锁等待队列 */
    vmm_spin_lock_irq(&wait_queue->lock);

    /* 带超时地休眠 VCPU */
    rc = __vmm_waitqueue_sleep(wait_queue, timeout_usecs);

    /* 解锁等待队列 */
    vmm_spin_unlock_irq(&wait_queue->lock);

    return rc;
}

/**
 * @brief          将 VCPU 强制从其所在的等待队列中移除
 *
 * @param[in]      vcpu 目标 VCPU 指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示 VCPU 未在等待队列中
 */
int vmm_waitqueue_forced_remove(vmm_vcpu_t *vcpu)
{
    irq_flags_t                flags;
    vmm_wait_queue_t          *wait_queue;
    struct vmm_waitqueue_priv *p = vcpu->wait_queue_private;

    /* 合法性检查 */
    if (!p || !p->wait_queue) {
        return VMM_ERR_FAIL;
    }

    wait_queue = p->wait_queue;

    /* 加锁等待队列 */
    vmm_spin_lock_irq_save(&wait_queue->lock, flags);

    /* 执行等待队列清理 */
    if (vcpu->wait_queue_cleanup != NULL) {
        vcpu->wait_queue_cleanup(vcpu);
    }

    /* 清除 VCPU 的等待队列上下文 */
    vcpu->wait_queue_lock    = NULL;
    vcpu->wait_queue_private = NULL;

    /* 解锁等待队列 */
    vmm_spin_unlock_irq_restore(&wait_queue->lock, flags);

    return VMM_OK;
}

/**
 * @brief          唤醒等待队列上的指定 VCPU（内部接口）
 *
 * @param[in]      wait_queue 等待队列指针
 * @param[in]      vcpu       待唤醒的 VCPU 指针
 *
 * @return         VMM_OK 表示成功；其它为调度器状态切换错误码
 *
 * @note           调用者必须持有 wait_queue->lock
 */
static int __vmm_waitqueue_wake(vmm_wait_queue_t *wait_queue, vmm_vcpu_t *vcpu)
{
    return vmm_scheduler_state_change(vcpu, VMM_VCPU_STATE_READY);
}

/**
 * @brief          唤醒等待队列上的指定 VCPU
 *
 * @param[in]      vcpu 待唤醒的 VCPU 指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示参数无效或 VCPU 不在等待
 */
int vmm_waitqueue_wake(vmm_vcpu_t *vcpu)
{
    int                        rc = VMM_OK;
    irq_flags_t                flags;
    vmm_wait_queue_t          *wait_queue;
    struct vmm_waitqueue_priv *p = vcpu->wait_queue_private;

    /* 合法性检查 */
    if (!vcpu || vcpu->is_normal || !p || !p->wait_queue) {
        return VMM_ERR_FAIL;
    }

    wait_queue = p->wait_queue;

    /* 加锁等待队列 */
    vmm_spin_lock_irq_save(&wait_queue->lock, flags);

    /* 尝试唤醒 VCPU */
    rc = __vmm_waitqueue_wake(wait_queue, vcpu);

    /* 解锁等待队列 */
    vmm_spin_unlock_irq_restore(&wait_queue->lock, flags);

    return rc;
}

/**
 * @brief          唤醒等待队列中的首个等待者（内部接口）
 *
 * @param[in]      wait_queue 等待队列指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_NOENT 表示队列为空；其它为错误码
 *
 * @note           调用者必须持有 wait_queue->lock
 */
int __vmm_waitqueue_wakefirst(vmm_wait_queue_t *wait_queue)
{
    vmm_vcpu_t *vcpu;

    /* 合法性检查 */
    BUG_ON(!wait_queue);

    /* 等待队列中应至少有一个 VCPU */
    if (list_empty(&wait_queue->vcpu_list) != 0) {
        return VMM_ERR_NOENT;
    }

    /* 取等待队列中的首个 VCPU */
    vcpu = list_entry(list_first(&wait_queue->vcpu_list), vmm_vcpu_t, wait_queue_head);

    /* 尝试恢复 VCPU */
    return __vmm_waitqueue_wake(wait_queue, vcpu);
}

/**
 * @brief          唤醒等待队列中的首个等待者
 *
 * @param[in]      wait_queue 等待队列指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_NOENT 表示队列为空；其它为错误码
 */
int vmm_waitqueue_wakefirst(vmm_wait_queue_t *wait_queue)
{
    int         rc;
    irq_flags_t flags;

    /* 合法性检查 */
    BUG_ON(!wait_queue);

    /* 加锁等待队列 */
    vmm_spin_lock_irq_save(&wait_queue->lock, flags);

    /* 唤醒等待队列中的首个 VCPU */
    rc = __vmm_waitqueue_wakefirst(wait_queue);

    /* 解锁等待队列 */
    vmm_spin_unlock_irq_restore(&wait_queue->lock, flags);

    return rc;
}

/**
 * @brief          唤醒等待队列中的所有等待者（内部接口）
 *
 * @param[in]      wait_queue 等待队列指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_NOENT 表示队列为空；其它为错误码
 *
 * @note           调用者必须持有 wait_queue->lock
 */
int __vmm_waitqueue_wakeall(vmm_wait_queue_t *wait_queue)
{
    int         rc;
    vmm_vcpu_t *vcpu  = NULL;
    vmm_vcpu_t *nvcpu = NULL;

    /* 合法性检查 */
    BUG_ON(!wait_queue);

    /* 等待队列中应至少有一个 VCPU */
    if (list_empty(&wait_queue->vcpu_list) != 0) {
        return VMM_ERR_NOENT;
    }

    /* 依次恢复所有 VCPU，直至队列为空 */
    list_for_each_entry_safe(vcpu, nvcpu, &wait_queue->vcpu_list, wait_queue_head)
    {
        /* 尝试恢复 VCPU */
        if ((rc = __vmm_waitqueue_wake(wait_queue, vcpu))) {
            /* 返回失败 */
            return rc;
        }
    }

    return VMM_OK;
}

/**
 * @brief          唤醒等待队列中的所有等待者
 *
 * @param[in]      wait_queue 等待队列指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_NOENT 表示队列为空；其它为错误码
 */
int vmm_waitqueue_wakeall(vmm_wait_queue_t *wait_queue)
{
    int         rc;
    irq_flags_t flags;

    /* 合法性检查 */
    BUG_ON(!wait_queue);

    /* 加锁等待队列 */
    vmm_spin_lock_irq_save(&wait_queue->lock, flags);

    /* 唤醒所有 VCPU，直至队列为空 */
    rc = __vmm_waitqueue_wakeall(wait_queue);

    /* 解锁等待队列 */
    vmm_spin_unlock_irq_restore(&wait_queue->lock, flags);

    return rc;
}
