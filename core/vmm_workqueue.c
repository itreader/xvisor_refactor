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
 * @file vmm_workqueue.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 工作队列（特殊工作线程）实现
 */

#include <libs/stringlib.h>
#include <vmm_compiler.h>

#include <vmm_cpu_hotplug.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_scheduler.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_workqueue.h>

static struct vmm_workqueue_ctrl wqctrl;

/**
 * @brief          检查工作是否处于新建（已初始化但未调度）状态
 *
 * @param[in]      work 工作结构体指针
 *
 * @return         TRUE 表示工作处于新建状态；work 为空或非新建
 *                 状态时返回 FALSE
 */
bool vmm_workqueue_work_isnew(vmm_work_t *work)
{
    bool        ret = FALSE;
    irq_flags_t flags;

    if (!work) {
        return FALSE;
    }

    vmm_spin_lock_irq_save(&work->lock, flags);

    ret = (work->flags & VMM_WORK_STATE_CREATED) ? TRUE : FALSE;

    vmm_spin_unlock_irq_restore(&work->lock, flags);

    return ret;
}

/**
 * @brief          检查工作是否正在执行中
 *
 * @param[in]      work 工作结构体指针
 *
 * @return         TRUE 表示工作正在执行；work 为空或非执行
 *                 状态时返回 FALSE
 */
bool vmm_workqueue_work_inprogress(vmm_work_t *work)
{
    bool        ret = FALSE;
    irq_flags_t flags;

    if (!work) {
        return FALSE;
    }

    vmm_spin_lock_irq_save(&work->lock, flags);

    ret = (work->flags & VMM_WORK_STATE_INPROGRESS) ? TRUE : FALSE;

    vmm_spin_unlock_irq_restore(&work->lock, flags);

    return ret;
}

/**
 * @brief          检查工作是否已完成
 *
 * @param[in]      work 工作结构体指针
 *
 * @return         TRUE 表示工作既未新建也不处于执行或已调度状态
 *                 （即已完成）；work 为空时返回 FALSE
 */
bool vmm_workqueue_work_completed(vmm_work_t *work)
{
    bool        ret = FALSE;
    irq_flags_t flags;

    if (!work) {
        return FALSE;
    }

    vmm_spin_lock_irq_save(&work->lock, flags);

    if ((work->flags & VMM_WORK_STATE_CREATED) != 0) {
        ret = FALSE;
    } else {
        if (!(work->flags & VMM_WORK_STATE_INPROGRESS) && !(work->flags & VMM_WORK_STATE_SCHEDULED)) {
            ret = TRUE;
        } else {
            ret = FALSE;
        }
    }

    vmm_spin_unlock_irq_restore(&work->lock, flags);

    return ret;
}

/**
 * @brief          停止指定的工作
 *
 * @param[in]      work 工作结构体指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示 work 为空
 *
 * @note           工作正在执行时以 VMM_THREAD_DEF_TIME_SLICE/1000
 *                 微秒为间隔自旋等待其结束（无超时上限）；随后清除
 *                 全部状态位并从等待队列中摘除
 */
int vmm_workqueue_stop_work(vmm_work_t *work)
{
    irq_flags_t flags;
    irq_flags_t flags1;

    if (!work) {
        return VMM_ERR_FAIL;
    }

stop_retry:
    vmm_spin_lock_irq_save(&work->lock, flags);

    if ((work->flags & VMM_WORK_STATE_INPROGRESS) != 0) {
        vmm_spin_unlock_irq_restore(&work->lock, flags);
        vmm_udelay(VMM_THREAD_DEF_TIME_SLICE / 1000);
        goto stop_retry;
    }

    if (work->wait_queue && (work->flags & VMM_WORK_STATE_SCHEDULED)) {
        vmm_spin_lock_irq_save(&(work->wait_queue)->lock, flags1);
        list_del(&work->head);
        vmm_spin_unlock_irq_restore(&(work->wait_queue)->lock, flags1);
    }

    work->flags &= ~VMM_WORK_STATE_CREATED;
    work->flags &= ~VMM_WORK_STATE_INPROGRESS;
    work->flags &= ~VMM_WORK_STATE_SCHEDULED;
    work->wait_queue = NULL;

    vmm_spin_unlock_irq_restore(&work->lock, flags);

    return VMM_OK;
}

/**
 * @brief          停止延迟工作（先停定时器再停其工作）
 *
 * @param[in]      work 延迟工作结构体指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示 work 为空；
 *                 否则返回定时器事件停止的错误码
 */
int vmm_workqueue_stop_delayed_work(struct vmm_delayed_work *work)
{
    int rc;

    if (!work) {
        return VMM_ERR_FAIL;
    }

    rc = vmm_timer_event_stop(&work->event);

    if (rc != 0) {
        return rc;
    }

    return vmm_workqueue_stop_work(&work->work);
}

/**
 * @brief          获取工作队列的后台线程
 *
 * @param[in]      wait_queue 工作队列结构体指针
 *
 * @return         工作队列的后台线程指针；wait_queue 为空时
 *                 返回 NULL
 */
vmm_thread_t *vmm_workqueue_get_thread(struct vmm_workqueue *wait_queue)
{
    return (wait_queue) ? wait_queue->thread : NULL;
}

/**
 * @brief          根据索引获取工作队列
 *
 * @param[in]      index 工作队列索引（从 0 开始）
 *
 * @return         对应索引的工作队列指针；索引非法或超出范围时
 *                 返回 NULL
 */
struct vmm_workqueue *vmm_workqueue_index2workqueue(int index)
{
    bool                  found;
    irq_flags_t           flags;
    struct vmm_workqueue *wait_queue;

    if (index < 0) {
        return NULL;
    }

    wait_queue = NULL;
    found      = FALSE;

    vmm_spin_lock_irq_save(&wqctrl.lock, flags);

    list_for_each_entry(wait_queue, &wqctrl.wq_list, head)
    {
        if (!index) {
            found = TRUE;
            break;
        }

        index--;
    }

    vmm_spin_unlock_irq_restore(&wqctrl.lock, flags);

    if (!found) {
        return NULL;
    }

    return wait_queue;
}

/**
 * @brief          获取工作队列的数量
 *
 * @return         已注册的工作队列数量
 */
uint32_t vmm_workqueue_count(void)
{
    return wqctrl.wq_count;
}

/**
 * @brief          刷新工作队列，等待清空全部待处理工作
 *
 * @param[in]      wait_queue 工作队列结构体指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示 wait_queue
 *                 为空
 *
 * @note           循环唤醒工作线程并让出处理器，直至工作列表清空
 *                 （无超时上限，可能长时间阻塞）
 */
int vmm_workqueue_flush(struct vmm_workqueue *wait_queue)
{
    irq_flags_t flags;

    if (!wait_queue) {
        return VMM_ERR_FAIL;
    }

    vmm_spin_lock_irq_save(&wait_queue->lock, flags);

    while (!list_empty(&wait_queue->work_list)) {
        vmm_spin_unlock_irq_restore(&wait_queue->lock, flags);

        /* 确保工作线程处于运行状态 */
        vmm_threads_wakeup(wait_queue->thread);

        /* 让出处理器，使工作线程有机会执行 */
        vmm_scheduler_yield();

        vmm_spin_lock_irq_save(&wait_queue->lock, flags);
    }

    vmm_spin_unlock_irq_restore(&wait_queue->lock, flags);

    return VMM_OK;
}

/**
 * @brief          调度工作到指定工作队列
 *
 * @param[in]      wait_queue 目标工作队列指针；为 NULL 时使用当前
 *                            主机 CPU 的系统工作队列
 * @param[in]      work       待调度的工作结构体指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示 work 为空；
 *                 VMM_ERR_ALREADY 表示工作已被调度
 */
int vmm_workqueue_schedule_work(struct vmm_workqueue *wait_queue, vmm_work_t *work)
{
    irq_flags_t flags;
    irq_flags_t flags1;

    if (!work) {
        return VMM_ERR_FAIL;
    }

    vmm_spin_lock_irq_save(&work->lock, flags);

    if ((work->flags & VMM_WORK_STATE_SCHEDULED) != 0) {
        vmm_spin_unlock_irq_restore(&work->lock, flags);
        return VMM_ERR_ALREADY;
    }

    if (!wait_queue) {
        wait_queue = wqctrl.system_workqueue[vmm_smp_processor_id()];
    }

    work->flags &= ~VMM_WORK_STATE_CREATED;
    work->flags |= VMM_WORK_STATE_SCHEDULED;
    work->wait_queue = wait_queue;

    vmm_spin_lock_irq_save(&wait_queue->lock, flags1);
    list_add_tail(&work->head, &wait_queue->work_list);
    vmm_spin_unlock_irq_restore(&wait_queue->lock, flags1);

    vmm_spin_unlock_irq_restore(&work->lock, flags);

    vmm_completion_complete(&wait_queue->work_avail);

    return VMM_OK;
}

/**
 * @brief          延迟工作的定时器到期回调
 *
 * @param[in]      ev 定时器事件指针，其 private 成员指向延迟工作
 *
 * @note           到期后将延迟工作重新调度到其绑定的工作队列
 */
static void delayed_work_timer_event(vmm_timer_event_t *ev)
{
    struct vmm_delayed_work *work = ev->private;

    vmm_workqueue_schedule_work(work->work.wait_queue, &work->work);
}

/**
 * @brief          调度延迟工作到工作队列
 *
 * @param[in]      wait_queue 目标工作队列指针；为 NULL 时使用当前
 *                            主机 CPU 的系统工作队列
 * @param[in]      work       待调度的延迟工作结构体指针
 * @param[in]      nsecs      延迟时长（纳秒）；为 0 时立即调度
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示 work 为空；
 *                 否则返回定时器事件启动的错误码
 */
int vmm_workqueue_schedule_delayed_work(struct vmm_workqueue *wait_queue, struct vmm_delayed_work *work, uint64_t nsecs)
{
    if (!wait_queue) {
        wait_queue = wqctrl.system_workqueue[vmm_smp_processor_id()];
    }

    if (!work) {
        return VMM_ERR_FAIL;
    }

    if (!nsecs) {
        return vmm_workqueue_schedule_work(wait_queue, &work->work);
    }

    work->work.wait_queue = wait_queue;
    INIT_TIMER_EVENT(&work->event, delayed_work_timer_event, work);

    return vmm_timer_event_start(&work->event, nsecs);
}

/**
 * @brief          工作队列后台线程主函数
 *
 * @param[in]      data 工作队列结构体指针
 *
 * @return         VMM_ERR_FAIL 表示参数为空；正常情况为无限循环，
 *                 不会返回
 *
 * @note           等待 work_avail 事件后逐个取出工作执行；每次执行
 *                 前检查调度状态，避免执行已被停止的工作
 */
static int workqueue_main(void *data)
{
    bool                  do_work;
    irq_flags_t           flags;
    struct vmm_workqueue *wait_queue = data;
    vmm_work_t           *work       = NULL;

    if (!wait_queue) {
        return VMM_ERR_FAIL;
    }

    for (;;) {
        vmm_completion_wait(&wait_queue->work_avail);

        vmm_spin_lock_irq_save(&wait_queue->lock, flags);

        while (!list_empty(&wait_queue->work_list)) {
            work = list_first_entry(&wait_queue->work_list, vmm_work_t, head);
            list_del(&work->head);
            vmm_spin_unlock_irq_restore(&wait_queue->lock, flags);

            do_work = FALSE;
            vmm_spin_lock_irq_save(&work->lock, flags);

            if ((work->flags & VMM_WORK_STATE_SCHEDULED) != 0) {
                work->flags &= ~VMM_WORK_STATE_SCHEDULED;
                work->flags |= VMM_WORK_STATE_INPROGRESS;
                do_work = TRUE;
            }

            vmm_spin_unlock_irq_restore(&work->lock, flags);

            if (do_work) {
                work->func(work);
                vmm_spin_lock_irq_save(&work->lock, flags);
                work->flags &= ~VMM_WORK_STATE_INPROGRESS;
                vmm_spin_unlock_irq_restore(&work->lock, flags);
            }

            vmm_spin_lock_irq_save(&wait_queue->lock, flags);
        }

        vmm_spin_unlock_irq_restore(&wait_queue->lock, flags);
    }

    return VMM_OK;
}

/**
 * @brief          创建并启动一个新的工作队列
 *
 * @param[in]      name     工作队列（及后台线程）名称
 * @param[in]      priority 后台线程优先级
 *
 * @return         新创建的工作队列指针；名称为空或内存分配、
 *                 线程创建/启动失败时返回 NULL
 */
struct vmm_workqueue *vmm_workqueue_create(const char *name, uint8_t priority)
{
    struct vmm_workqueue *wait_queue;
    irq_flags_t           flags;

    if (!name) {
        return NULL;
    }

    wait_queue = vmm_zalloc(sizeof(struct vmm_workqueue));

    if (!wait_queue) {
        return NULL;
    }

    INIT_SPIN_LOCK(&wait_queue->lock);
    INIT_LIST_HEAD(&wait_queue->head);
    INIT_LIST_HEAD(&wait_queue->work_list);
    INIT_COMPLETION(&wait_queue->work_avail);

    wait_queue->thread = vmm_threads_create(name, workqueue_main, wait_queue, priority, VMM_THREAD_DEF_TIME_SLICE);

    if (!wait_queue->thread) {
        vmm_free(wait_queue);
        return NULL;
    }

    if (vmm_threads_start(wait_queue->thread) != 0) {
        vmm_threads_destroy(wait_queue->thread);
        vmm_free(wait_queue);
        return NULL;
    }

    vmm_spin_lock_irq_save(&wqctrl.lock, flags);

    list_add_tail(&wait_queue->head, &wqctrl.wq_list);
    wqctrl.wq_count++;

    vmm_spin_unlock_irq_restore(&wqctrl.lock, flags);

    return wait_queue;
}

/**
 * @brief          销毁指定的工作队列
 *
 * @param[in]      wait_queue 待销毁的工作队列指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示 wait_queue
 *                 为空；否则返回刷新或线程停止的错误码
 *
 * @note           先刷新队列并停止后台线程，再从全局链表摘除并
 *                 释放内存；调用者需确保不再有新工作调度到该队列
 */
int vmm_workqueue_destroy(struct vmm_workqueue *wait_queue)
{
    int         rc;
    irq_flags_t flags;

    if (!wait_queue) {
        return VMM_ERR_FAIL;
    }

    if ((rc = vmm_workqueue_flush(wait_queue))) {
        return rc;
    }

    if ((rc = vmm_threads_stop(wait_queue->thread))) {
        return rc;
    }

    vmm_spin_lock_irq_save(&wqctrl.lock, flags);

    list_del(&wait_queue->head);
    wqctrl.wq_count--;

    vmm_spin_unlock_irq_restore(&wqctrl.lock, flags);

    vmm_free(wait_queue);

    return VMM_OK;
}

/**
 * @brief          CPU 上线时为该 CPU 创建系统工作队列
 *
 * @param[in]      cpu_hotplug CPU 热插拔通知结构体指针（未使用）
 * @param[in]      cpu         上线的 CPU 编号
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示工作队列创建
 *                 失败；否则返回线程亲和性设置的错误码
 */
static int workqueue_startup(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    char system_workqueue_name[VMM_FIELD_NAME_SIZE];

    /* 以默认线程优先级创建一个系统工作队列 */
    vmm_snprintf(system_workqueue_name, sizeof(system_workqueue_name), "system_workqueue/%d", cpu);
    wqctrl.system_workqueue[cpu] = vmm_workqueue_create(system_workqueue_name, VMM_THREAD_DEF_PRIORITY);

    if (!wqctrl.system_workqueue[cpu]) {
        return VMM_ERR_FAIL;
    }

    return vmm_threads_set_affinity(wqctrl.system_workqueue[cpu]->thread, vmm_cpumask_of(cpu));
}

static vmm_cpu_hotplug_notify_t workqueue_cpu_hotplug = {
    .name    = "WORKQUEUE",
    .state   = VMM_CPU_HOTPLUG_STATE_WORKQUEUE,
    .startup = workqueue_startup,
};

/**
 * @brief          初始化工作队列子系统
 *
 * @return         VMM_OK 表示 CPU 热插拔通知注册成功；否则返回
 *                 注册失败的错误码
 *
 * @note           各个 CPU 的系统工作队列由热插拔通知在 CPU 上线
 *                 时创建
 */
int __init vmm_workqueue_init(void)
{
    /* 清零控制结构体 */
    memset(&wqctrl, 0, sizeof(wqctrl));

    /* 初始化控制结构体中的自旋锁 */
    INIT_SPIN_LOCK(&wqctrl.lock);

    /* 初始化工作队列链表 */
    INIT_LIST_HEAD(&wqctrl.wq_list);

    /* 初始化工作队列计数 */
    wqctrl.wq_count = 0;

    /* 注册 CPU 热插拔通知 */
    return vmm_cpu_hotplug_register(&workqueue_cpu_hotplug, TRUE);
}
