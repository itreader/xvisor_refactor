/**
 * Copyright (c) 2019 Anup Patel.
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
 * @file vmm_cpu_hotplug.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief CPU 热插拔（CPU Hotplug）通知器实现
 */

#include <vmm_compiler.h>
#include <vmm_cpu_hotplug.h>
#include <vmm_cpumask.h>
#include <vmm_error.h>
#include <vmm_per_cpu.h>
#include <vmm_smp.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

/**
 * @brief CPU 热插拔状态结构，记录单个 CPU 上各阶段通知的完成状态
 */
struct cpu_hotplug_state {
    vmm_rwlock_t                lock;  /**< 保护状态字段的读写锁 */
    enum vmm_cpu_hotplug_states state; /**< 当前热插拔状态 */
};

static DEFINE_PER_CPU(struct cpu_hotplug_state, chpstate);
static DEFINE_RWLOCK(notify_lock);
static LIST_HEAD(notify_list);

/**
 * @brief          获取指定 CPU 的热插拔状态
 *
 * @param[in]      cpu CPU 编号
 *
 * @return         当前热插拔状态枚举值；CPU 不可用时返回 OFFLINE
 */
enum vmm_cpu_hotplug_states vmm_cpu_hotplug_get_state(uint32_t cpu)
{
    uint32_t                  ret;
    struct cpu_hotplug_state *chps;

    if (!vmm_cpu_possible(cpu)) {
        return VMM_CPU_HOTPLUG_STATE_OFFLINE;
    }

    chps = &per_cpu(chpstate, cpu);

    vmm_read_lock_lite(&chps->lock);
    ret = chps->state;
    vmm_read_unlock_lite(&chps->lock);

    return ret;
}

/**
 * @brief          设置当前 CPU 的热插拔状态并触发相应阶段通知
 *
 * @param[in]      state 目标状态值
 *
 * @return         VMM_OK 表示成功；否则返回中断的通知器回调错误码
 *
 * @note           状态升高时按注册顺序调用各通知器的 startup 回调；
 *                 状态降低时按注册逆序调用 teardown 回调
 */
int vmm_cpu_hotplug_set_state(uint32_t state)
{
    int                       ret      = VMM_OK;
    bool                      teardown = FALSE;
    uint32_t                  cpu      = vmm_smp_processor_id();
    vmm_cpu_hotplug_notify_t *chpn     = NULL;
    struct cpu_hotplug_state *chps     = &per_cpu(chpstate, cpu);

    vmm_read_lock_lite(&notify_lock);

    vmm_write_lock_lite(&chps->lock);

    if (chps->state < state) {
        list_for_each_entry(chpn, &notify_list, head)
        {
            if (chpn->startup && (chps->state < chpn->state) && (chpn->state <= state)) {
                DPRINTF("CPU%d: state=%d notifier=%s %s()\n", cpu, chpn->state, chpn->name, "startup");
                ret = chpn->startup(chpn, cpu);

                if (ret) {
                    break;
                }
            }
        }
    } else if (chps->state > state) {
        teardown = TRUE;
        list_for_each_entry_reverse(chpn, &notify_list, head)
        {
            if (chpn->teardown && (state < chpn->state) && (chpn->state <= chps->state)) {
                DPRINTF("CPU%d: state=%d notifier=%s %s()\n", cpu, chpn->state, chpn->name, "teardown");
                ret = chpn->teardown(chpn, cpu);

                if (ret) {
                    break;
                }
            }
        }
    }

    chps->state = state;

    vmm_write_unlock_lite(&chps->lock);

    vmm_read_unlock_lite(&notify_lock);

    if (ret && chpn) {
        vmm_printf(
            "CPU%d: hotplug state=%d notifier=%s %s() failed "
            "(error %d)\n",
            cpu, chpn->state, chpn->name, (teardown) ? "teardown" : "startup", ret);
    }

    return ret;
}

/**
 * @brief          新通知器注册后在其他 CPU 上同步调用 startup 回调
 *
 * @param[in]      arg1 已注册的 CPU 热插拔通知器指针
 * @param[in]      arg2 未使用
 * @param[in]      arg3 未使用
 *
 * @note           作为 IPI 异步调用目标函数执行；仅当通知器状态不高于
 *                 本地 CPU 当前状态时才调用其 startup 回调
 */
static void cpu_hotplug_register_sync(void *arg1, void *arg2, void *arg3)
{
    uint32_t                  cpu         = vmm_smp_processor_id();
    vmm_cpu_hotplug_notify_t *cpu_hotplug = arg1;
    struct cpu_hotplug_state *chps        = &per_cpu(chpstate, cpu);

    vmm_read_lock_lite(&chps->lock);

    if (cpu_hotplug->startup && (cpu_hotplug->state <= chps->state)) {
        cpu_hotplug->startup(cpu_hotplug, cpu);
    }

    vmm_read_unlock_lite(&chps->lock);
}

/**
 * @brief          注册 CPU 热插拔通知器
 *
 * @param[in]      cpu_hotplug    待注册的通知器指针
 * @param[in]      invoke_startup 是否立即为已达状态的 CPU 调用 startup 回调
 *
 * @return         VMM_OK 表示成功；VMM_ERR_INVALID 表示参数无效；
 *                 VMM_ERR_EXIST 表示该通知器已注册
 *
 * @note           通知器按 state 升序插入链表；若 invoke_startup 为 TRUE，
 *                 则对当前 CPU 直接调用并对其他在线 CPU 通过 IPI 异步调用
 */
int vmm_cpu_hotplug_register(vmm_cpu_hotplug_notify_t *cpu_hotplug, bool invoke_startup)
{
    uint32_t                  cpu;
    uint32_t                  curr_cpu;
    bool                      found = FALSE;
    struct cpu_hotplug_state *chps  = NULL;
    vmm_cpu_hotplug_notify_t *chpn  = NULL;

    if (!cpu_hotplug) {
        return VMM_ERR_INVALID;
    }

    if (cpu_hotplug->state <= VMM_CPU_HOTPLUG_STATE_OFFLINE) {
        return VMM_ERR_INVALID;
    }

    vmm_write_lock_lite(&notify_lock);

    list_for_each_entry(chpn, &notify_list, head)
    {
        if (chpn == cpu_hotplug) {
            found = TRUE;
            break;
        }
    }

    if (found) {
        vmm_write_unlock_lite(&notify_lock);
        return VMM_ERR_EXIST;
    }

    found = FALSE;
    list_for_each_entry(chpn, &notify_list, head)
    {
        if (cpu_hotplug->state < chpn->state) {
            found = TRUE;
            break;
        }
    }

    if (found) {
        list_add_tail(&cpu_hotplug->head, &chpn->head);
    } else {
        list_add_tail(&cpu_hotplug->head, &notify_list);
    }

    vmm_write_unlock_lite(&notify_lock);

    if (!invoke_startup || !cpu_hotplug->startup) {
        goto done;
    }

    curr_cpu = vmm_smp_processor_id();
    chps     = &per_cpu(chpstate, curr_cpu);
    vmm_read_lock_lite(&chps->lock);

    if (cpu_hotplug->state <= chps->state) {
        cpu_hotplug->startup(cpu_hotplug, curr_cpu);
    }

    vmm_read_unlock_lite(&chps->lock);

    for_each_online_cpu(cpu)
    {
        if (cpu == curr_cpu) {
            continue;
        }

        chps = &per_cpu(chpstate, cpu);
        vmm_read_lock_lite(&chps->lock);

        if (cpu_hotplug->state <= chps->state) {
            vmm_smp_ipi_async_call(vmm_cpumask_of(cpu), cpu_hotplug_register_sync, cpu_hotplug, NULL, NULL);
        }

        vmm_read_unlock_lite(&chps->lock);
    }

done:
    return VMM_OK;
}

/**
 * @brief          注销 CPU 热插拔通知器
 *
 * @param[in]      cpu_hotplug 待注销的通知器指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_INVALID 表示参数为空；
 *                 VMM_ERR_NOTAVAIL 表示该通知器未注册
 */
int vmm_cpu_hotplug_unregister(vmm_cpu_hotplug_notify_t *cpu_hotplug)
{
    bool                      found = FALSE;
    vmm_cpu_hotplug_notify_t *chpn;

    if (!cpu_hotplug) {
        return VMM_ERR_INVALID;
    }

    vmm_write_lock_lite(&notify_lock);

    list_for_each_entry(chpn, &notify_list, head)
    {
        if (chpn == cpu_hotplug) {
            found = TRUE;
            break;
        }
    }

    if (!found) {
        vmm_write_unlock_lite(&notify_lock);
        return VMM_ERR_NOTAVAIL;
    }

    list_del(&cpu_hotplug->head);

    vmm_write_unlock_lite(&notify_lock);

    return VMM_OK;
}

/**
 * @brief          初始化 CPU 热插拔子系统
 *
 * @return         VMM_OK 表示成功
 *
 * @note           将各可能 CPU 的热插拔状态初始化为 OFFLINE
 */
int __init vmm_cpu_hotplug_init(void)
{
    uint32_t                  cpu;
    struct cpu_hotplug_state *chps;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for_each_possible_cpu(cpu)
    {
        chps = &per_cpu(chpstate, cpu);
        INIT_RW_LOCK(&chps->lock);
        chps->state = VMM_CPU_HOTPLUG_STATE_OFFLINE;
    }

    return VMM_OK;
}
