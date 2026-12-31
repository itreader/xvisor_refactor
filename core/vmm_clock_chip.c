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
 * @file vmm_clock_chip.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 时钟芯片（Clock Chip）管理实现
 */

#include <arch_timer.h>
#include <vmm_clock_chip.h>
#include <vmm_cpu_hotplug.h>
#include <vmm_error.h>
#include <vmm_host_irq.h>
#include <vmm_limits.h>
#include <vmm_smp.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

/**
 * @brief 时钟芯片管理器控制结构
 */
struct vmm_clock_chip_ctrl {
    vmm_spinlock_t lock;            /**< 保护时钟芯片链表的自旋锁 */
    double_list_t  clock_chip_list; /**< 已注册时钟芯片的双向链表 */
};

static struct vmm_clock_chip_ctrl ccctrl;

/**
 * @brief          默认时钟芯片事件处理器
 *
 * @param[in]      cc 时钟芯片结构体指针
 *
 * @note           时钟芯片未注册自定义事件处理器时使用，仅忽略事件
 */
static void default_event_handler(vmm_clock_chip_t *cc)
{
    /* 忽略事件，不做任何处理 */
}

/**
 * @brief          设置时钟芯片的事件处理器
 *
 * @param[in]      cc            时钟芯片结构体指针
 * @param[in]      event_handler 事件处理器回调函数
 */
void vmm_clock_chip_set_event_handler(vmm_clock_chip_t *cc, void (*event_handler)(vmm_clock_chip_t *))
{
    if (cc && event_handler) {
        cc->event_handler = event_handler;
    }
}

/**
 * @brief          为时钟芯片编程下一次到期事件
 *
 * @param[in]      cc         时钟芯片结构体指针
 * @param[in]      now_ns     当前时间（纳秒）
 * @param[in]      expires_ns 事件到期时间（纳秒）
 *
 * @return         时钟芯片 set_next_event 回调的返回值；仅单次
 *                 触发模式下会真正编程硬件，周期模式直接返回 0；
 *                 expires_ns 早于 now_ns 时返回 VMM_ERR_FAIL
 *
 * @note           事件间隔会被限制在 [min_delta_ns, max_delta_ns]
 *                 范围内
 */
int vmm_clock_chip_program_event(vmm_clock_chip_t *cc, uint64_t now_ns, uint64_t expires_ns)
{
    uint64_t clc;
    uint64_t delta;

    if (expires_ns < now_ns) {
        return VMM_ERR_FAIL;
    }

    if (cc->mode != VMM_CLOCKCHIP_MODE_ONESHOT) {
        return 0;
    }

    delta          = expires_ns - now_ns;
    cc->next_event = expires_ns;

    if (delta > cc->max_delta_ns) {
        delta = cc->max_delta_ns;
    }

    if (delta < cc->min_delta_ns) {
        delta = cc->min_delta_ns;
    }

    clc = delta * cc->mult;
    clc >>= cc->shift;

    return cc->set_next_event((uint64_t)clc, cc);
}

/**
 * @brief          设置时钟芯片的工作模式
 *
 * @param[in]      cc   时钟芯片结构体指针
 * @param[in]      mode 目标工作模式
 *
 * @note           仅当目标模式与当前模式不同时才调用硬件回调；
 *                 切换到单次触发（ONESHOT）模式时若 mult 为 0
 *                 将触发内核异常
 */
void vmm_clock_chip_set_mode(vmm_clock_chip_t *cc, vmm_clock_chip_mode_e mode)
{
    if (cc && cc->mode != mode) {
        cc->set_mode(mode, cc);
        cc->mode = mode;

        /* 换算系数 mult 为 0 会导致计算错误，禁止使用 */
        if (mode == VMM_CLOCKCHIP_MODE_ONESHOT) {
            if (!cc->mult) {
                vmm_panic("%s: clockchip mult=0 not allowed\n", __func__);
            }
        }
    }
}

/**
 * @brief          注册一个时钟芯片
 *
 * @param[in]      cc 待注册的时钟芯片结构体指针
 *
 * @return         VMM_OK 表示注册成功；VMM_ERR_FAIL 表示 cc 为空
 *                 或该时钟芯片已注册
 *
 * @note           注册后事件处理器默认为 default_event_handler，
 *                 bound_on 重置为未绑定状态
 */
int vmm_clock_chip_register(vmm_clock_chip_t *cc)
{
    bool              found;
    irq_flags_t       flags;
    vmm_clock_chip_t *cct;

    if (!cc) {
        return VMM_ERR_FAIL;
    }

    cct   = NULL;
    found = FALSE;

    vmm_spin_lock_irq_save(&ccctrl.lock, flags);

    list_for_each_entry(cct, &ccctrl.clock_chip_list, head)
    {
        if (cct == cc) {
            found = TRUE;
            break;
        }
    }

    if (found) {
        vmm_spin_unlock_irq_restore(&ccctrl.lock, flags);
        return VMM_ERR_FAIL;
    }

    INIT_LIST_HEAD(&cc->head);
    cc->event_handler = default_event_handler;
    cc->bound_on      = UINT_MAX;
    list_add_tail(&cc->head, &ccctrl.clock_chip_list);

    vmm_spin_unlock_irq_restore(&ccctrl.lock, flags);

    return VMM_OK;
}

/**
 * @brief          注销一个时钟芯片
 *
 * @param[in]      cc 待注销的时钟芯片结构体指针
 *
 * @return         VMM_OK 表示注销成功；VMM_ERR_FAIL 表示 cc 为空
 *                 或时钟芯片链表为空；VMM_ERR_NOTAVAIL 表示该
 *                 时钟芯片未注册
 */
int vmm_clock_chip_unregister(vmm_clock_chip_t *cc)
{
    bool              found;
    irq_flags_t       flags;
    vmm_clock_chip_t *cct;

    if (!cc) {
        return VMM_ERR_FAIL;
    }

    vmm_spin_lock_irq_save(&ccctrl.lock, flags);

    if (list_empty(&ccctrl.clock_chip_list) != 0) {
        vmm_spin_unlock_irq_restore(&ccctrl.lock, flags);
        return VMM_ERR_FAIL;
    }

    cct   = NULL;
    found = FALSE;
    list_for_each_entry(cct, &ccctrl.clock_chip_list, head)
    {
        if (cct == cc) {
            found = TRUE;
            break;
        }
    }

    if (!found) {
        vmm_spin_unlock_irq_restore(&ccctrl.lock, flags);
        return VMM_ERR_NOTAVAIL;
    }

    list_del(&cc->head);

    vmm_spin_unlock_irq_restore(&ccctrl.lock, flags);

    return VMM_OK;
}

/**
 * @brief          为指定主机 CPU 绑定评级最高的空闲时钟芯片
 *
 * @param[in]      host_cpu 主机 CPU 编号
 *
 * @return         绑定的时钟芯片结构体指针；无可用芯片或 CPU
 *                 编号越界时返回 NULL
 *
 * @note           绑定成功时会把时钟芯片的中断亲和性设置为该
 *                 主机 CPU
 */
vmm_clock_chip_t *vmm_clock_chip_bind_best(uint32_t host_cpu)
{
    int                  best_rating;
    irq_flags_t          flags;
    const vmm_cpumask_t *mask;
    vmm_clock_chip_t    *cc      = NULL;
    vmm_clock_chip_t    *best_cc = NULL;

    if (CONFIG_CPU_COUNT <= host_cpu) {
        return NULL;
    }

    mask        = vmm_cpumask_of(host_cpu);
    cc          = NULL;
    best_cc     = NULL;
    best_rating = 0;

    vmm_spin_lock_irq_save(&ccctrl.lock, flags);

    list_for_each_entry(cc, &ccctrl.clock_chip_list, head)
    {
        if ((cc->rating > best_rating) && (cc->bound_on == UINT_MAX) && vmm_cpumask_intersects(cc->cpumask, mask)) {
            best_cc     = cc;
            best_rating = cc->rating;
        }
    }

    if (best_cc != NULL) {
        vmm_host_irq_set_affinity(best_cc->hirq, mask, TRUE);
        best_cc->bound_on = host_cpu;
    }

    vmm_spin_unlock_irq_restore(&ccctrl.lock, flags);

    return best_cc;
}

/**
 * @brief          解绑时钟芯片
 *
 * @param[in]      cc 待解绑的时钟芯片结构体指针
 *
 * @return         VMM_OK 表示解绑成功；VMM_ERR_INVALID 表示 cc 为空
 */
int vmm_clock_chip_unbind(vmm_clock_chip_t *cc)
{
    irq_flags_t flags;

    if (!cc) {
        return VMM_ERR_INVALID;
    }

    vmm_spin_lock_irq_save(&ccctrl.lock, flags);
    cc->bound_on = UINT_MAX;
    vmm_spin_unlock_irq_restore(&ccctrl.lock, flags);

    return VMM_OK;
}

/**
 * @brief          按索引获取已注册的时钟芯片
 *
 * @param[in]      index 时钟芯片链表中的索引（从 0 开始）
 *
 * @return         时钟芯片结构体指针；索引越界时返回 NULL
 */
vmm_clock_chip_t *vmm_clock_chip_get(int index)
{
    bool              found;
    irq_flags_t       flags;
    vmm_clock_chip_t *cc;

    if (index < 0) {
        return NULL;
    }

    vmm_spin_lock_irq_save(&ccctrl.lock, flags);

    cc    = NULL;
    found = FALSE;

    list_for_each_entry(cc, &ccctrl.clock_chip_list, head)
    {
        if (!index) {
            found = TRUE;
            break;
        }

        index--;
    }

    vmm_spin_unlock_irq_restore(&ccctrl.lock, flags);

    if (!found) {
        return NULL;
    }

    return cc;
}

/**
 * @brief          获取已注册时钟芯片的数量
 *
 * @return         时钟芯片管理器中的时钟芯片数量
 */
uint32_t vmm_clock_chip_count(void)
{
    uint32_t          retval = 0;
    irq_flags_t       flags;
    vmm_clock_chip_t *cc;

    vmm_spin_lock_irq_save(&ccctrl.lock, flags);

    list_for_each_entry(cc, &ccctrl.clock_chip_list, head)
    {
        retval++;
    }

    vmm_spin_unlock_irq_restore(&ccctrl.lock, flags);

    return retval;
}

/**
 * @brief          架构特定的时钟芯片初始化（弱函数）
 *
 * @return         VMM_OK 表示成功；失败返回错误码
 *
 * @note           架构未提供实现时使用本默认弱函数，直接返回 VMM_OK
 */
int __weak arch_clock_chip_init(void)
{
    /* 默认弱实现：架构未提供时钟芯片初始化时使用 */
    return VMM_OK;
}

/**
 * @brief          设备树节点匹配回调：初始化匹配到的时钟芯片节点
 *
 * @param[in]      node  匹配到的设备树节点指针
 * @param[in]      match 匹配的节点 ID 表项指针，其 data 字段为
 *                       该节点的时钟芯片初始化回调
 * @param[in]      data  用户数据指针（未使用）
 *
 * @note           仅当匹配表项提供了初始化回调时才执行初始化，
 *                 并在详细模式下打印失败信息
 */
static void __init clockchip_nidtable_found(vmm_device_tree_node_t *node, const struct vmm_device_tree_nodeid *match, void *data)
{
    int                   err;
    vmm_clock_chip_init_t init_fn = match->data;

    if (!init_fn) {
        return;
    }

    err = init_fn(node);
#ifdef CONFIG_VERBOSE_MODE

    if (err) {
        vmm_printf("%s: CPU%d Init %s node failed (error %d)\n", __func__, vmm_smp_processor_id(), node->name, err);
    }

#else
    (void)err;
#endif
}

/**
 * @brief          CPU 热插拔启动回调：初始化架构相关的时钟芯片
 *
 * @param[in]      cpu_hotplug CPU 热插拔通知器指针
 * @param[in]      cpu         正在启动的 CPU 编号
 *
 * @return         VMM_OK 表示成功；否则返回架构初始化错误码
 */
static int clockchip_startup(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    int rc;

    /* 初始化架构相关的时钟芯片 */
    if ((rc = arch_clock_chip_init())) {
        return rc;
    }

    return VMM_OK;
}

static vmm_cpu_hotplug_notify_t clockchip_cpu_hotplug = {
    .name    = "CLOCKCHIP",
    .state   = VMM_CPU_HOTPLUG_STATE_CLOCKCHIP,
    .startup = clockchip_startup,
};

/**
 * @brief          初始化时钟芯片管理器
 *
 * @return         VMM_OK 表示初始化成功；否则返回 CPU 热插拔
 *                 通知器注册的错误码
 */
int __init vmm_clock_chip_init(void)
{
    const struct vmm_device_tree_nodeid *clock_chip_matches;

    /* 初始化时钟芯片链表锁 */
    INIT_SPIN_LOCK(&ccctrl.lock);

    /* 初始化时钟芯片链表 */
    INIT_LIST_HEAD(&ccctrl.clock_chip_list);

    /* 探测所有匹配 "clockchip" 节点 ID 表的设备树节点 */
    clock_chip_matches = vmm_device_tree_nidtable_create_matches("clockchip");

    if (clock_chip_matches != NULL) {
        vmm_device_tree_iterate_matching(NULL, clock_chip_matches, clockchip_nidtable_found, NULL);
    }

    /* 注册 CPU 热插拔通知器 */
    return vmm_cpu_hotplug_register(&clockchip_cpu_hotplug, TRUE);
}
