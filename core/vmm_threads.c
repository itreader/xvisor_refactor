/**
 * Copyright (c) 2010 Himanshu Chauhan.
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
 * @file vmm_threads.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @author Anup Patel (anup@brainfault.org)
 * @brief Hypervisor 线程实现，线程运行在 VCPU 之上
 */

#include <libs/stringlib.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_main.h>
#include <vmm_scheduler.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>
#include <vmm_threads.h>

/**
 * @brief 线程子系统全局控制结构
 */
struct vmm_threads_ctrl {
    vmm_cpumask_t  default_affinity; /**< 新建线程的默认 CPU 亲和性 */
    vmm_spinlock_t lock;             /**< 保护线程链表的自旋锁 */
    uint32_t       thread_count;     /**< 活动线程数量 */
    double_list_t  thread_list;      /**< 活动线程链表 */
};

static struct vmm_threads_ctrl thctrl;

/**
 * @brief          启动线程（踢醒其 VCPU）
 *
 * @param[in]      thread_info 线程结构体指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示 thread_info
 *                 为空；否则返回 VCPU 踢醒的错误码
 */
int vmm_threads_start(vmm_thread_t *thread_info)
{
    int rc;

    if (!thread_info) {
        return VMM_ERR_FAIL;
    }

    if ((rc = vmm_manager_vcpu_kick(thread_info->vcpu_on_thread))) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief          停止线程（复位其 VCPU）
 *
 * @param[in]      thread_info 线程结构体指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示 thread_info
 *                 为空；否则返回 VCPU 复位的错误码
 */
int vmm_threads_stop(vmm_thread_t *thread_info)
{
    int rc;

    if (!thread_info) {
        return VMM_ERR_FAIL;
    }

    if ((rc = vmm_manager_vcpu_reset(thread_info->vcpu_on_thread))) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief          使线程休眠（暂停其 VCPU）
 *
 * @param[in]      thread_info 线程结构体指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示 thread_info
 *                 为空；否则返回 VCPU 暂停的错误码
 */
int vmm_threads_sleep(vmm_thread_t *thread_info)
{
    int rc;

    if (!thread_info) {
        return VMM_ERR_FAIL;
    }

    if ((rc = vmm_manager_vcpu_pause(thread_info->vcpu_on_thread))) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief          唤醒休眠中的线程（恢复其 VCPU）
 *
 * @param[in]      thread_info 线程结构体指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示 thread_info
 *                 为空；否则返回 VCPU 恢复的错误码
 */
int vmm_threads_wakeup(vmm_thread_t *thread_info)
{
    int rc;

    if (!thread_info) {
        return VMM_ERR_FAIL;
    }

    if ((rc = vmm_manager_vcpu_resume(thread_info->vcpu_on_thread))) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief          获取线程 ID
 *
 * @param[in]      thread_info 线程结构体指针
 *
 * @return         线程 ID（即其 VCPU 的 ID）；thread_info 为空时
 *                 返回 0
 */
uint32_t vmm_threads_get_id(vmm_thread_t *thread_info)
{
    if (!thread_info) {
        return 0;
    }

    return thread_info->vcpu_on_thread->id;
}

/**
 * @brief          获取线程优先级
 *
 * @param[in]      thread_info 线程结构体指针
 *
 * @return         线程优先级；thread_info 为空时返回 0
 */
uint8_t vmm_threads_get_priority(vmm_thread_t *thread_info)
{
    if (!thread_info) {
        return 0;
    }

    return thread_info->vcpu_on_thread->priority;
}

/**
 * @brief          获取线程名称
 *
 * @param[out]     dst         存储线程名称的缓冲区（长度至少
 *                             VMM_FIELD_NAME_SIZE）
 * @param[in]      thread_info 线程结构体指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示参数为空
 */
int vmm_threads_get_name(char *dst, vmm_thread_t *thread_info)
{
    if (!thread_info || !dst) {
        return VMM_ERR_FAIL;
    }

    strcpy(dst, thread_info->vcpu_on_thread->name);

    return VMM_OK;
}

/**
 * @brief          获取线程状态
 *
 * @param[in]      thread_info 线程结构体指针
 *
 * @return         VMM_THREAD_STATE_CREATED/SLEEPING/STOPPED/RUNNING
 *                 之一；参数为空或状态未知时返回 -1
 */
int vmm_threads_get_state(vmm_thread_t *thread_info)
{
    int      rc = -1;
    uint32_t state;

    if (!thread_info) {
        rc = -1;
    } else {
        state = vmm_manager_vcpu_get_state(thread_info->vcpu_on_thread);

        if (state & VMM_VCPU_STATE_RESET) {
            rc = VMM_THREAD_STATE_CREATED;
        } else if (state & (VMM_VCPU_STATE_READY | VMM_VCPU_STATE_RUNNING)) {
            rc = VMM_THREAD_STATE_RUNNING;
        } else if (state & VMM_VCPU_STATE_PAUSED) {
            rc = VMM_THREAD_STATE_SLEEPING;
        } else if (state & VMM_VCPU_STATE_HALTED) {
            rc = VMM_THREAD_STATE_STOPPED;
        } else {
            rc = -1;
        }
    }

    return rc;
}

/**
 * @brief          获取线程当前所在的主机 CPU 编号
 *
 * @param[in]      thread_info 线程结构体指针
 * @param[out]     host_cpu    存储主机 CPU 编号的位置
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示参数为空；
 *                 否则返回 VCPU 查询的错误码
 */
int vmm_threads_get_hcpu(vmm_thread_t *thread_info, uint32_t *host_cpu)
{
    if (!thread_info || !host_cpu) {
        return VMM_ERR_FAIL;
    }

    return vmm_manager_vcpu_get_hcpu(thread_info->vcpu_on_thread, host_cpu);
}

/**
 * @brief          将线程迁移到指定主机 CPU
 *
 * @param[in]      thread_info 线程结构体指针
 * @param[in]      host_cpu    目标主机 CPU 编号
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示 thread_info
 *                 为空；否则返回 VCPU 迁移的错误码
 */
int vmm_thread_set_hcpu(vmm_thread_t *thread_info, uint32_t host_cpu)
{
    if (!thread_info) {
        return VMM_ERR_FAIL;
    }

    return vmm_manager_vcpu_set_hcpu(thread_info->vcpu_on_thread, host_cpu);
}

/**
 * @brief          获取线程的 CPU 亲和性掩码
 *
 * @param[in]      thread_info 线程结构体指针
 *
 * @return         线程的 CPU 亲和性掩码指针；thread_info 为空时
 *                 返回 NULL
 */
const vmm_cpumask_t *vmm_threads_get_affinity(vmm_thread_t *thread_info)
{
    if (!thread_info) {
        return NULL;
    }

    return vmm_manager_vcpu_get_affinity(thread_info->vcpu_on_thread);
}

/**
 * @brief          设置线程的 CPU 亲和性
 *
 * @param[in]      thread_info 线程结构体指针
 * @param[in]      cpu_mask    目标 CPU 亲和性掩码
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示参数为空；
 *                 VMM_ERR_INVALID 表示掩码与在线 CPU 无交集；
 *                 否则返回 VCPU 亲和性设置的错误码
 *
 * @note           先强制绑定全部在线 CPU 再设置目标掩码，
 *                 确保目标 CPU 上已有线程副本可接管执行
 */
int vmm_threads_set_affinity(vmm_thread_t *thread_info, const vmm_cpumask_t *cpu_mask)
{
    int           rc;
    vmm_cpumask_t mask;

    if (!thread_info || !cpu_mask) {
        return VMM_ERR_FAIL;
    }

    /* 校验亲和性掩码 */
    vmm_cpumask_and(&mask, cpu_mask, cpu_online_mask);

    if (!vmm_cpumask_weight(&mask)) {
        return VMM_ERR_INVALID;
    }

    /* 先强制绑定全部在线 CPU */
    rc = vmm_manager_vcpu_set_affinity(thread_info->vcpu_on_thread, cpu_online_mask);

    if (rc != 0) {
        return rc;
    }

    /* 再设置最终掩码 */
    return vmm_manager_vcpu_set_affinity(thread_info->vcpu_on_thread, cpu_mask);
}

/**
 * @brief          根据线程 ID 查找线程
 *
 * @param[in]      thread_id 线程 ID（即其 VCPU 的 ID）
 *
 * @return         匹配的线程指针；未找到时返回 NULL
 */
vmm_thread_t *vmm_threads_id2thread(uint32_t thread_id)
{
    bool          found;
    irq_flags_t   flags;
    vmm_thread_t *thread_info;

    thread_info = NULL;
    found       = FALSE;

    /* 加锁线程控制结构 */
    vmm_spin_lock_irq_save(&thctrl.lock, flags);

    list_for_each_entry(thread_info, &thctrl.thread_list, head)
    {
        if (thread_info->vcpu_on_thread->id == thread_id) {
            found = TRUE;
            break;
        }
    }

    /* 解锁线程控制结构 */
    vmm_spin_unlock_irq_restore(&thctrl.lock, flags);

    if (!found) {
        return NULL;
    }

    return thread_info;
}

/**
 * @brief          根据索引查找线程
 *
 * @param[in]      index 线程在活动链表中的索引（从 0 开始）
 *
 * @return         对应索引的线程指针；索引非法或超出范围时
 *                 返回 NULL
 */
vmm_thread_t *vmm_threads_index2thread(int index)
{
    bool          found;
    irq_flags_t   flags;
    vmm_thread_t *thread_info;

    if (index < 0) {
        return NULL;
    }

    thread_info = NULL;
    found       = FALSE;

    /* 加锁线程控制结构 */
    vmm_spin_lock_irq_save(&thctrl.lock, flags);

    list_for_each_entry(thread_info, &thctrl.thread_list, head)
    {
        if (!index) {
            found = TRUE;
            break;
        }

        index--;
    }

    /* 解锁线程控制结构 */
    vmm_spin_unlock_irq_restore(&thctrl.lock, flags);

    if (!found) {
        return NULL;
    }

    return thread_info;
}

/**
 * @brief          获取线程总数
 *
 * @return         当前活动线程数量
 */
uint32_t vmm_threads_count(void)
{
    return thctrl.thread_count;
}

/**
 * @brief          线程 VCPU 的入口函数
 *
 * @note           在目标线程的 VCPU 上下文中执行：查找线程结构体、
 *                 运行线程函数、记录返回值并停止线程；线程函数
 *                 返回后进入挂起状态等待被销毁
 */
static void vmm_threads_entry(void)
{
    vmm_vcpu_t   *vcpu        = vmm_scheduler_current_vcpu();
    vmm_thread_t *thread_info = NULL;

    /* 合法性检查 */
    if (!vcpu) {
        vmm_panic("Error: Null vcpu at thread entry.\n");
    }

    /* 合法性检查 */
    thread_info = vmm_threads_id2thread(vcpu->id);

    if (!thread_info) {
        vmm_panic("Error: Null thread at thread entry.\n");
    }

    /* 进入线程函数 */
    thread_info->thread_ret_value = thread_info->thread_func(thread_info->tdata);

    /* 线程已结束，将其停止 */
    vmm_threads_stop(thread_info);

    /* 该线程已无事可做，等待被其他上下文销毁，暂时挂起 */
    vmm_hang();
}

/**
 * @brief          创建实时线程
 *
 * @param[in]      thread_name       线程名称
 * @param[in]      thread_fn         线程入口函数
 * @param[in]      thread_data       传给线程函数的私有数据
 * @param[in]      thread_priority   线程优先级
 * @param[in]      thread_nsecs      线程时间片（纳秒）；为 0 时使用
 *                                   默认时间片 VMM_THREAD_DEF_TIME_SLICE
 * @param[in]      thread_deadline   线程截止期限（纳秒）；小于
 *                                   时间片时自动提升为时间片值
 * @param[in]      thread_periodicity 线程周期（纳秒）；小于截止
 *                                   期限时自动提升为截止期限值
 *
 * @return         新创建的线程指针；参数为空或资源分配失败时
 *                 返回 NULL
 */
vmm_thread_t *vmm_threads_create_rt(
    const char *thread_name, int (*thread_fn)(void *udata), void *thread_data, uint8_t thread_priority, uint64_t thread_nsecs,
    uint64_t thread_deadline, uint64_t thread_periodicity)
{
    irq_flags_t   flags;
    vmm_thread_t *thread_info;
    vmm_cpumask_t mask;

    /* 合法性检查 */
    if (!thread_name || !thread_fn) {
        return NULL;
    }

    /* 准备亲和性掩码：默认亲和性与在线 CPU 求交集 */
    vmm_cpumask_and(&mask, &thctrl.default_affinity, cpu_online_mask);

    if (!vmm_cpumask_weight(&mask)) {
        memcpy(&mask, cpu_online_mask, sizeof(mask));
    }

    /* 创建线程结构体实例 */
    thread_info = vmm_malloc(sizeof(vmm_thread_t));

    if (!thread_info) {
        return NULL;
    }

    thread_info->thread_func        = thread_fn;
    thread_info->tdata              = thread_data;
    thread_info->thread_nanoseconds = thread_nsecs;

    if (thread_info->thread_nanoseconds == 0) {
        thread_info->thread_nanoseconds = VMM_THREAD_DEF_TIME_SLICE;
    }

    thread_info->thread_deadline = thread_deadline;

    if (thread_info->thread_deadline < thread_info->thread_nanoseconds) {
        thread_info->thread_deadline = thread_info->thread_nanoseconds;
    }

    thread_info->thread_periodicity = thread_periodicity;

    if (thread_info->thread_periodicity < thread_info->thread_deadline) {
        thread_info->thread_periodicity = thread_info->thread_deadline;
    }

    /* 为该线程创建孤儿 VCPU */
    thread_info->vcpu_on_thread = vmm_manager_vcpu_orphan_create(
        thread_name, (virtual_addr_t)&vmm_threads_entry, CONFIG_THREAD_STACK_SIZE, thread_priority, thread_nsecs, thread_deadline, thread_periodicity,
        &mask);

    if (!thread_info->vcpu_on_thread) {
        vmm_free(thread_info);
        return NULL;
    }

    /* 加锁线程控制结构 */
    vmm_spin_lock_irq_save(&thctrl.lock, flags);

    list_add_tail(&thread_info->head, &thctrl.thread_list);
    thctrl.thread_count++;

    /* 解锁线程控制结构 */
    vmm_spin_unlock_irq_restore(&thctrl.lock, flags);

    return thread_info;
}

/**
 * @brief          销毁线程
 *
 * @param[in]      thread_info 线程结构体指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示 thread_info
 *                 为空；否则返回孤儿 VCPU 销毁的错误码
 *
 * @note           调用者需确保线程已停止且不再被使用；函数从全局
 *                 链表摘除线程、销毁其孤儿 VCPU 并释放内存
 */
int vmm_threads_destroy(vmm_thread_t *thread_info)
{
    int         rc = VMM_OK;
    irq_flags_t flags;

    /* 合法性检查 */
    if (!thread_info) {
        return VMM_ERR_FAIL;
    }

    /* 加锁线程控制结构 */
    vmm_spin_lock_irq_save(&thctrl.lock, flags);

    list_del(&thread_info->head);
    thctrl.thread_count--;

    /* 解锁线程控制结构 */
    vmm_spin_unlock_irq_restore(&thctrl.lock, flags);

    /* 销毁线程的孤儿 VCPU */
    if ((rc = vmm_manager_vcpu_orphan_destroy(thread_info->vcpu_on_thread))) {
        return rc;
    }

    /* 释放线程结构体内存 */
    vmm_free(thread_info);

    return VMM_OK;
}

/**
 * @brief          初始化线程子系统
 *
 * @return         VMM_OK 表示初始化成功
 *
 * @note           从设备树 chosen 节点的 affinity 属性读取各 CPU
 *                 的默认亲和性配置（属性值非法的项自动忽略）
 */
int __init vmm_threads_init(void)
{
    uint32_t                cpu;
    int                     index;
    vmm_device_tree_node_t *node;

    /* 清零线程控制结构体并设置空的默认亲和性 */
    memset(&thctrl, 0, sizeof(thctrl));

    thctrl.default_affinity = VMM_CPU_MASK_NONE;

    node                    = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_CHOSEN_NODE_NAME);

    if (node != NULL) {
        index = 0;

        while (vmm_device_tree_read_u32_atindex(node, VMM_DEVICE_TREE_THREADS_AFFINITY_ATTR_NAME, &cpu, index) == VMM_OK) {
            /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (cpu < CONFIG_CPU_COUNT) {
                vmm_cpumask_set_cpu(cpu, &thctrl.default_affinity);
            }

            index++;
        }

        vmm_device_tree_dref_node(node);
    }

    INIT_SPIN_LOCK(&thctrl.lock);
    INIT_LIST_HEAD(&thctrl.thread_list);

    return VMM_OK;
}
