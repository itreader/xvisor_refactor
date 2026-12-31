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
 * @file vmm_completion.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 完成量（Completion）同步原语实现
 */

#include <arch_cpu_irq.h>
#include <vmm_completion.h>
#include <vmm_error.h>
#include <vmm_stdio.h>

/* complete_all() 使用的完成计数极大值，用于唤醒所有当前及后续等待者 */
#define VMM_COMPLETION_DONE_ALL (0x7FFFFFFFU)

/**
 * @brief          检查完成量是否已被触发
 *
 * @param[in]      cmpl 完成量指针
 *
 * @return         已完成返回 TRUE，否则返回 FALSE
 */
bool vmm_completion_done(vmm_completion_t *cmpl)
{
    bool        ret = TRUE;
    irq_flags_t flags;

    BUG_ON(!cmpl);

    vmm_spin_lock_irq_save(&cmpl->wait_queue.lock, flags);

    if (!cmpl->done) {
        ret = FALSE;
    }

    vmm_spin_unlock_irq_restore(&cmpl->wait_queue.lock, flags);

    return ret;
}

/**
 * @brief          等待完成量被触发的内部通用实现
 *
 * @param[in]      cmpl    完成量指针
 * @param[in,out]  timeout 超时时间指针，单位纳秒；NULL 表示无限等待
 *
 * @return         VMM_OK 表示成功；VMM_ERR_TIMEDOUT 表示超时；其它为错误码
 *
 * @note           调用者必须处于孤儿（orphan）上下文（即调度器线程上下文）。
 *                 超时由底层等待队列实现：输入非零相对超时纳秒值，
 *                 成功返回时被更新为剩余时间，超时则置为 0
 */
static int completion_wait_common(vmm_completion_t *cmpl, uint64_t *timeout)
{
    int         rc = VMM_OK;
    irq_flags_t flags;

    BUG_ON(!cmpl);
    BUG_ON(!vmm_scheduler_orphan_context());

    vmm_spin_lock_irq_save(&cmpl->wait_queue.lock, flags);

    if (!cmpl->done) {
        rc = __vmm_waitqueue_sleep(&cmpl->wait_queue, timeout);
    }

    if (cmpl->done != 0U) {
        cmpl->done--;
    }

    vmm_spin_unlock_irq_restore(&cmpl->wait_queue.lock, flags);

    return rc;
}

/**
 * @brief          无限等待完成量被触发
 *
 * @param[in]      cmpl 完成量指针
 *
 * @return         VMM_OK 表示成功；其它为错误码
 *
 * @note           等待（或检查）成功后消费一次完成计数（done 减一）
 */
int vmm_completion_wait(vmm_completion_t *cmpl)
{
    return completion_wait_common(cmpl, NULL);
}

/**
 * @brief          带超时等待完成量被触发
 *
 * @param[in]      cmpl    完成量指针
 * @param[in,out]  timeout 超时时间指针，单位纳秒：
 *                         输入为相对超时时间（为 0 时立即返回 VMM_ERR_TIMEDOUT）；
 *                         成功返回时被更新为剩余时间，已超时则置为 0
 *
 * @return         VMM_OK 表示成功；VMM_ERR_TIMEDOUT 表示超时；其它为错误码
 *
 * @note           超时后返回 VMM_ERR_TIMEDOUT 并终止本次等待；
 *                 等待（或检查）成功后消费一次完成计数（done 减一）
 */
int vmm_completion_wait_timeout(vmm_completion_t *cmpl, uint64_t *timeout)
{
    return completion_wait_common(cmpl, timeout);
}

/**
 * @brief          触发一次完成量（增加完成计数并唤醒第一个等待者）
 *
 * @param[in]      cmpl 完成量指针
 *
 * @return         VMM_OK 表示成功；其它为错误码
 */
int vmm_completion_complete(vmm_completion_t *cmpl)
{
    int         rc = VMM_OK;
    irq_flags_t flags;

    BUG_ON(!cmpl);

    vmm_spin_lock_irq_save(&cmpl->wait_queue.lock, flags);

    cmpl->done++;
    rc = __vmm_waitqueue_wakefirst(&cmpl->wait_queue);

    vmm_spin_unlock_irq_restore(&cmpl->wait_queue.lock, flags);

    return rc;
}

/**
 * @brief          触发完成量，仅唤醒第一个等待者
 *
 * @param[in]      cmpl 完成量指针
 *
 * @return         VMM_OK 表示成功；其它为错误码
 *
 * @note           仅当完成量尚未处于已触发状态时才增加计数并唤醒，
 *                 适用于多个生产者只需通知一次的场景
 */
int vmm_completion_complete_once(vmm_completion_t *cmpl)
{
    int         rc = VMM_OK;
    irq_flags_t flags;

    BUG_ON(!cmpl);

    vmm_spin_lock_irq_save(&cmpl->wait_queue.lock, flags);

    if (!cmpl->done) {
        cmpl->done++;
        rc = __vmm_waitqueue_wakefirst(&cmpl->wait_queue);
    }

    vmm_spin_unlock_irq_restore(&cmpl->wait_queue.lock, flags);

    return rc;
}

/**
 * @brief          触发完成量，唤醒所有等待者
 *
 * @param[in]      cmpl 完成量指针
 *
 * @return         VMM_OK 表示成功；其它为错误码
 *
 * @note           将完成计数提升为极大值，唤醒所有当前等待者，
 *                 并使之后调用等待接口的执行流也立即返回
 */
int vmm_completion_complete_all(vmm_completion_t *cmpl)
{
    int         rc = VMM_OK;
    irq_flags_t flags;

    BUG_ON(!cmpl);

    vmm_spin_lock_irq_save(&cmpl->wait_queue.lock, flags);

    cmpl->done += VMM_COMPLETION_DONE_ALL;
    rc = __vmm_waitqueue_wakeall(&cmpl->wait_queue);

    vmm_spin_unlock_irq_restore(&cmpl->wait_queue.lock, flags);

    return rc;
}
