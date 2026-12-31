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
 * @file vmm_mutex.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 互斥锁（Mutex）实现
 */

#include <arch_cpu_irq.h>
#include <vmm_error.h>
#include <vmm_mutex.h>
#include <vmm_scheduler.h>
#include <vmm_stdio.h>

/**
 * @brief          VCPU 资源清理回调：释放该 VCPU 持有的互斥锁
 *
 * @param[in]      vcpu     即将清理的 VCPU 指针
 * @param[in]      vcpu_res 资源条目指针（指向互斥锁内嵌的 res 成员）
 *
 * @note           若该 VCPU 正是锁的持有者，则强制释放锁并唤醒所有等待者，
 *                 防止 VCPU 销毁后锁被永久持有
 */
void __vmm_mutex_cleanup(vmm_vcpu_t *vcpu, vmm_vcpu_resource_t *vcpu_res)
{
    irq_flags_t  flags;
    vmm_mutex_t *mut = container_of(vcpu_res, vmm_mutex_t, res);

    if (!vcpu || !vcpu_res) {
        return;
    }

    vmm_spin_lock_irq_save(&mut->wait_queue.lock, flags);

    if (mut->lock && mut->owner == vcpu) {
        mut->lock  = 0;
        mut->owner = NULL;
        __vmm_waitqueue_wakeall(&mut->wait_queue);
    }

    vmm_spin_unlock_irq_restore(&mut->wait_queue.lock, flags);
}

/**
 * @brief          检查互斥锁是否可用（未被任何 VCPU 持有）
 *
 * @param[in]      mut 互斥锁指针
 *
 * @return         可用返回 TRUE，已被持有返回 FALSE
 */
bool vmm_mutex_avail(vmm_mutex_t *mut)
{
    bool        ret;
    irq_flags_t flags;

    BUG_ON(!mut);

    vmm_spin_lock_irq_save(&mut->wait_queue.lock, flags);
    ret = (mut->lock) ? FALSE : TRUE;
    vmm_spin_unlock_irq_restore(&mut->wait_queue.lock, flags);

    return ret;
}

/**
 * @brief          获取互斥锁的持有者
 *
 * @param[in]      mut 互斥锁指针
 *
 * @return         当前持有者的 VCPU 指针；锁未被持有时返回 NULL
 */
vmm_vcpu_t *vmm_mutex_owner(vmm_mutex_t *mut)
{
    vmm_vcpu_t *ret;
    irq_flags_t flags;

    BUG_ON(!mut);

    vmm_spin_lock_irq_save(&mut->wait_queue.lock, flags);
    ret = mut->owner;
    vmm_spin_unlock_irq_restore(&mut->wait_queue.lock, flags);

    return ret;
}

/**
 * @brief          释放互斥锁
 *
 * @param[in]      mut 互斥锁指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_INVALID 表示当前 VCPU 并非持有者
 *
 * @note           递归锁语义：每次 vmm_mutex_lock() 需对应一次释放，
 *                 持有计数归零时唤醒第一个等待者
 */
int vmm_mutex_unlock(vmm_mutex_t *mut)
{
    int         rc = VMM_ERR_INVALID;
    irq_flags_t flags;
    vmm_vcpu_t *current_vcpu = vmm_scheduler_current_vcpu();

    BUG_ON(!mut);
    BUG_ON(!vmm_scheduler_orphan_context());

    vmm_spin_lock_irq_save(&mut->wait_queue.lock, flags);

    if (mut->lock && mut->owner == current_vcpu) {
        mut->lock--;

        if (!mut->lock) {
            mut->owner = NULL;
            vmm_manager_vcpu_resource_remove(current_vcpu, &mut->res);
            rc = __vmm_waitqueue_wakefirst(&mut->wait_queue);

            if (rc == VMM_ERR_NOENT) {
                rc = VMM_OK;
            }
        } else {
            rc = VMM_OK;
        }
    }

    vmm_spin_unlock_irq_restore(&mut->wait_queue.lock, flags);

    return rc;
}

/**
 * @brief          尝试获取互斥锁（非阻塞）
 *
 * @param[in]      mut 互斥锁指针
 *
 * @return         获取成功返回 1；锁已被其它 VCPU 持有返回 0
 *
 * @note           递归锁语义：若当前 VCPU 已持有该锁，则直接增加持有计数并返回 1
 */
int vmm_mutex_trylock(vmm_mutex_t *mut)
{
    int         ret          = 0;
    vmm_vcpu_t *current_vcpu = vmm_scheduler_current_vcpu();

    BUG_ON(!mut);
    BUG_ON(!vmm_scheduler_orphan_context());

    vmm_spin_lock_irq(&mut->wait_queue.lock);

    if (!mut->lock) {
        mut->lock++;
        vmm_manager_vcpu_resource_add(current_vcpu, &mut->res);
        mut->owner = current_vcpu;
        ret        = 1;
    } else if (mut->owner == current_vcpu) {
        /*
         * If VCPU owning the lock try to acquire it again then let
         * it acquire lock multiple times (as-per POSIX standard).
         */
        mut->lock++;
        ret = 1;
    } else {
    }

    vmm_spin_unlock_irq(&mut->wait_queue.lock);

    return ret;
}

/**
 * @brief          获取互斥锁的内部通用实现
 *
 * @param[in]      mut     互斥锁指针
 * @param[in,out]  timeout 超时时间指针，单位纳秒；NULL 表示无限等待
 *
 * @return         VMM_OK 表示成功；VMM_ERR_TIMEDOUT 表示超时；其它为错误码
 *
 * @note           调用者必须处于孤儿（orphan）上下文；
 *                 支持 POSIX 风格递归获取（同一 VCPU 重复获取只增加计数）
 */
static int mutex_lock_common(vmm_mutex_t *mut, uint64_t *timeout)
{
    int         rc = VMM_OK;
    irq_flags_t flags;
    vmm_vcpu_t *current_vcpu = vmm_scheduler_current_vcpu();

    BUG_ON(!mut);
    BUG_ON(!vmm_scheduler_orphan_context());

    vmm_spin_lock_irq_save(&mut->wait_queue.lock, flags);

    while (mut->lock != 0U) {
        /*
         * If VCPU owning the lock try to acquire it again then let
         * it acquire lock multiple times (as-per POSIX standard).
         */
        if (mut->owner == current_vcpu) {
            break;
        }

        rc = __vmm_waitqueue_sleep(&mut->wait_queue, timeout);

        if (rc != 0) {
            /* Timeout or some other failure */
            break;
        }
    }

    if (rc == VMM_OK) {
        if (!mut->lock) {
            mut->lock = 1;
            vmm_manager_vcpu_resource_add(current_vcpu, &mut->res);
            mut->owner = current_vcpu;
        } else {
            mut->lock++;
        }
    }

    vmm_spin_unlock_irq_restore(&mut->wait_queue.lock, flags);

    return rc;
}

/**
 * @brief          获取互斥锁（无限等待）
 *
 * @param[in]      mut 互斥锁指针
 *
 * @return         VMM_OK 表示成功；其它为错误码
 */
int vmm_mutex_lock(vmm_mutex_t *mut)
{
    return mutex_lock_common(mut, NULL);
}

/**
 * @brief          带超时获取互斥锁
 *
 * @param[in]      mut     互斥锁指针
 * @param[in,out]  timeout 超时时间指针，单位纳秒：
 *                         输入为相对超时时间；成功返回时被更新为剩余时间
 *
 * @return         VMM_OK 表示成功；VMM_ERR_TIMEDOUT 表示超时；其它为错误码
 *
 * @note           超时后返回 VMM_ERR_TIMEDOUT 并放弃本次获取
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int vmm_mutex_lock_timeout(vmm_mutex_t *mut, uint64_t *timeout)
{
    return mutex_lock_common(mut, timeout);
}
