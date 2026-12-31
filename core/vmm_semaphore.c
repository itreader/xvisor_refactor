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
 * @file vmm_semaphore.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 信号量（Semaphore）实现
 */

#include <arch_cpu_irq.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_semaphore.h>
#include <vmm_stdio.h>

/**
 * @brief   信号量资源结构，记录单个 VCPU 对信号量的持有信息
 */
struct vmm_semaphore_resource {
    double_list_t       head;  /**< 挂入 sem->res_list 的链表节点 */
    uint32_t            count; /**< 该 VCPU 持有的信号量计数 */
    vmm_semaphore_t    *sem;   /**< 所属信号量 */
    vmm_vcpu_t         *vcpu;  /**< 资源所属 VCPU */
    vmm_vcpu_resource_t res;   /**< VCPU 资源条目（用于清理通知） */
};

/**
 * @brief          查找指定 VCPU 的信号量资源
 *
 * @param[in]      sem  信号量指针
 * @param[in]      vcpu VCPU 指针
 *
 * @return         找到的资源指针；未找到返回 NULL
 *
 * @note           调用者必须持有信号量等待队列锁
 */
static struct vmm_semaphore_resource *__semaphore_find_resource(vmm_semaphore_t *sem, vmm_vcpu_t *vcpu)
{
    bool                           found = FALSE;
    struct vmm_semaphore_resource *sres;

    list_for_each_entry(sres, &sem->res_list, head)
    {
        if (sres->vcpu == vcpu) {
            found = TRUE;
            break;
        }
    }

    return (found) ? sres : NULL;
}

/**
 * @brief          获取信号量资源链表中的首个资源
 *
 * @param[in]      sem 信号量指针
 *
 * @return         首个资源指针；链表为空时返回 NULL
 *
 * @note           调用者必须持有信号量等待队列锁
 */
static struct vmm_semaphore_resource *__semaphore_first_resource(vmm_semaphore_t *sem)
{
    if (list_empty(&sem->res_list) != 0) {
        return NULL;
    }

    return list_first_entry(&sem->res_list, struct vmm_semaphore_resource, head);
}

/**
 * @brief          VCPU 资源清理回调：归还该 VCPU 持有的信号量计数
 *
 * @param[in]      vcpu     即将清理的 VCPU 指针
 * @param[in]      vcpu_res 资源条目指针（指向资源结构内嵌的 res 成员）
 *
 * @note           归还计数时受信号量上限（limit）约束；若确有计数归还，
 *                 则唤醒等待队列中的所有等待者；随后释放资源内存
 */
static void __vmm_semaphore_cleanup(vmm_vcpu_t *vcpu, vmm_vcpu_resource_t *vcpu_res)
{
    irq_flags_t                    flags;
    bool                           wake_all = FALSE;
    struct vmm_semaphore_resource *sres     = container_of(vcpu_res, struct vmm_semaphore_resource, res);
    vmm_semaphore_t               *sem      = sres->sem;

    if (!sres || !sem || (sres->vcpu != vcpu)) {
        return;
    }

    vmm_spin_lock_irq_save(&sem->wait_queue.lock, flags);

    if (sres->count != 0U) {
        sem->value += sres->count;

        if (sem->value > sem->limit) {
            sem->value = sem->limit;
        }

        sres->count = 0;
        wake_all    = TRUE;
    }

    list_del(&sres->head);
    vmm_free(sres);

    if (wake_all) {
        __vmm_waitqueue_wakeall(&sem->wait_queue);
    }

    vmm_spin_unlock_irq_restore(&sem->wait_queue.lock, flags);
}

/**
 * @brief          获取信号量当前可用计数
 *
 * @param[in]      sem 信号量指针
 *
 * @return         当前可用计数（sem->value）
 */
uint32_t vmm_semaphore_avail(vmm_semaphore_t *sem)
{
    uint32_t    ret;
    irq_flags_t flags;

    BUG_ON(!sem);

    vmm_spin_lock_irq_save(&sem->wait_queue.lock, flags);

    ret = sem->value;

    vmm_spin_unlock_irq_restore(&sem->wait_queue.lock, flags);

    return ret;
}

/**
 * @brief          获取信号量最大限制值
 *
 * @param[in]      sem 信号量指针
 *
 * @return         信号量上限（sem->limit）
 */
uint32_t vmm_semaphore_limit(vmm_semaphore_t *sem)
{
    uint32_t    ret;
    irq_flags_t flags;

    BUG_ON(!sem);

    vmm_spin_lock_irq_save(&sem->wait_queue.lock, flags);

    ret = sem->limit;

    vmm_spin_unlock_irq_restore(&sem->wait_queue.lock, flags);

    return ret;
}

/**
 * @brief          释放信号量（V 操作）
 *
 * @param[in]      sem 信号量指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_INVALID 表示计数已达上限
 *
 * @note           优先归还当前 VCPU 持有的计数，否则归还给等待队列中的首个等待者
 */
int vmm_semaphore_up(vmm_semaphore_t *sem)
{
    int                            rc = VMM_OK;
    irq_flags_t                    flags;
    vmm_vcpu_t                    *current_vcpu = vmm_scheduler_current_vcpu();
    struct vmm_semaphore_resource *sres;

    BUG_ON(!sem);
    BUG_ON(!sem->limit);

    vmm_spin_lock_irq_save(&sem->wait_queue.lock, flags);

    if (sem->value < sem->limit) {
        sem->value++;

        sres = __semaphore_find_resource(sem, current_vcpu);

        if (!sres) {
            sres = __semaphore_first_resource(sem);
        }

        if (sres != NULL) {
            if (sres->count != 0U) {
                sres->count--;
            }

            if (!sres->count) {
                vmm_manager_vcpu_resource_remove(sres->vcpu, &sres->res);
                list_del(&sres->head);
                vmm_free(sres);
            }
        }

        rc = __vmm_waitqueue_wakefirst(&sem->wait_queue);

        if (rc == VMM_ERR_NOENT) {
            rc = VMM_OK;
        }
    } else {
        rc = VMM_ERR_INVALID;
    }

    vmm_spin_unlock_irq_restore(&sem->wait_queue.lock, flags);

    return rc;
}

/**
 * @brief          获取信号量的内部通用实现（P 操作）
 *
 * @param[in]      sem     信号量指针
 * @param[in,out]  timeout 超时时间指针，单位纳秒；NULL 表示无限等待
 *
 * @return         VMM_OK 表示成功；VMM_ERR_TIMEDOUT 表示超时；其它为错误码
 *
 * @note           调用者必须处于孤儿（orphan）上下文；
 *                 获取成功后记录资源并递减可用计数
 */
static int semaphore_down_common(vmm_semaphore_t *sem, uint64_t *timeout)
{
    int                            rc = VMM_OK;
    irq_flags_t                    flags;
    vmm_vcpu_t                    *current_vcpu = vmm_scheduler_current_vcpu();
    struct vmm_semaphore_resource *sres;

    BUG_ON(!sem);
    BUG_ON(!sem->limit);
    BUG_ON(!vmm_scheduler_orphan_context());

    vmm_spin_lock_irq_save(&sem->wait_queue.lock, flags);

    while (!sem->value) {
        rc = __vmm_waitqueue_sleep(&sem->wait_queue, timeout);

        if (rc != 0) {
            /* Timeout or some other failure */
            break;
        }
    }

    if (rc == VMM_OK) {
        sres = __semaphore_find_resource(sem, current_vcpu);

        if (!sres) {
            sres = vmm_zalloc(sizeof(*sres));
            BUG_ON(!sres);
            INIT_LIST_HEAD(&sres->head);
            sres->count       = 0;
            sres->sem         = sem;
            sres->vcpu        = current_vcpu;
            sres->res.name    = "vmm_semaphore";
            sres->res.cleanup = __vmm_semaphore_cleanup;
            list_add_tail(&sres->head, &sem->res_list);
            vmm_manager_vcpu_resource_add(current_vcpu, &sres->res);
        }

        sres->count++;
        sem->value--;
    }

    vmm_spin_unlock_irq_restore(&sem->wait_queue.lock, flags);

    return rc;
}

/**
 * @brief          获取信号量（P 操作，无限等待）
 *
 * @param[in]      sem 信号量指针
 *
 * @return         VMM_OK 表示成功；其它为错误码
 */
int vmm_semaphore_down(vmm_semaphore_t *sem)
{
    return semaphore_down_common(sem, NULL);
}

/**
 * @brief          带超时获取信号量（P 操作）
 *
 * @param[in]      sem     信号量指针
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









int vmm_semaphore_down_timeout(vmm_semaphore_t *sem, uint64_t *timeout)
{
    return semaphore_down_common(sem, timeout);
}
