/**
 * Copyright (c) 2010 Anup Patel.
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
 * @file vmm_timer.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 定时器（Timer）子系统实现
 */

#include <arch_cpu_irq.h>
#include <libs/stringlib.h>
#include <vmm_clock_chip.h>
#include <vmm_clocksource.h>
#include <vmm_cpu_hotplug.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_per_cpu.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>

/**
 * @brief 每个主机 CPU 的本地定时器控制结构
 */
struct vmm_timer_local_ctrl {
    vmm_timecounter_t  tc;              /**< 本地时间计数器 */
    vmm_clock_chip_t  *cc;              /**< 绑定的时钟芯片 */
    bool               started;         /**< 定时器是否已启动 */
    bool               inprocess;       /**< 是否正在处理到期事件 */
    uint64_t           next_event;      /**< 下一次事件到期的时间戳（纳秒） */
    vmm_timer_event_t *curr;            /**< 当前编程的事件指针 */
    vmm_rwlock_t       event_list_lock; /**< 保护事件列表的读写锁 */
    double_list_t      event_list;      /**< 按到期时间排序的活动事件列表 */
};

static DEFINE_PER_CPU(struct vmm_timer_local_ctrl, tlc);

static vmm_timecounter_t ref_tc;

/**
 * @brief          获取当前 CPU 定时器时钟源的频率
 *
 * @return         时钟源频率（Hz）；时钟源不存在时返回 0
 */
uint32_t vmm_timer_clocksource_frequency(void)
{
    return vmm_timecounter_clocksource_frequency(&this_cpu(tlc).tc);
}

/**
 * @brief          获取当前 CPU 定时器时钟芯片的频率
 *
 * @return         时钟芯片频率（Hz）
 */
uint32_t vmm_timer_clock_chip_frequency(void)
{
    return vmm_clock_chip_frequency(this_cpu(tlc).cc);
}

#if defined(CONFIG_PROFILE)
/**
 * @brief          获取性能分析专用的定时器时间戳
 *
 * @return         当前时间戳（纳秒）
 *
 * @note           使用不更新 timecounter 状态的读取接口，
 *                 避免性能分析导致系统挂死
 */
uint64_t __notrace vmm_timer_timestamp_for_profile(void)
{
    return vmm_timecounter_read_for_profile(&this_cpu(tlc).tc);
}
#endif

/**
 * @brief          将时钟周期数转换为纳秒
 *
 * @param[in]      cycles 相对时间起点 0 的时钟周期数
 *
 * @return         换算得到的纳秒数
 */
uint64_t vmm_timer_cycles_to_ns(uint64_t cycles)
{
    irq_flags_t        flags;
    uint64_t           nanosecs;
    vmm_timecounter_t *tc = &this_cpu(tlc).tc;

    arch_cpu_irq_save(flags);
    nanosecs = vmm_clocksource_delta2nsecs(cycles & tc->cs->mask, tc->cs->mult, tc->cs->shift);
    arch_cpu_irq_restore(flags);

    return nanosecs;
}

/**
 * @brief          将以绝对周期值表示的时刻转换为相对当前的纳秒差
 *
 * @param[in]      cycles 目标时刻的时钟周期计数值
 *
 * @return         从当前时刻到目标时刻的纳秒差；目标早于当前
 *                 时返回 0
 */
uint64_t vmm_timer_delta_cycles_to_ns(uint64_t cycles)
{
    irq_flags_t        flags;
    uint64_t           ns_delta;
    uint64_t           cycles_now;
    uint64_t           cycles_delta;
    vmm_timecounter_t *tc = &this_cpu(tlc).tc;

    arch_cpu_irq_save(flags);
    cycles_now = tc->cs->read(tc->cs);

    if (cycles > cycles_now) {
        cycles_delta = (cycles - cycles_now) & tc->cs->mask;
    } else {
        cycles_delta = 0;
    }

    ns_delta = vmm_clocksource_delta2nsecs(cycles_delta, tc->cs->mult, tc->cs->shift);
    arch_cpu_irq_restore(flags);

    return ns_delta;
}

/**
 * @brief          读取当前 CPU 的定时器时间戳
 *
 * @return         当前时间戳（纳秒）
 */
uint64_t vmm_timer_timestamp(void)
{
    uint64_t    ret;
    irq_flags_t flags;

    arch_cpu_irq_save(flags);
    ret = vmm_timecounter_read(&this_cpu(tlc).tc);
    arch_cpu_irq_restore(flags);

    return ret;
}

/**
 * @brief          为本地定时器调度下一个最早到期的事件
 *
 * @param[in]      tlcp 本地定时器控制结构体指针
 *
 * @note           调用者必须持有 tlcp->event_list_lock；定时器
 *                 未启动、正在处理事件或列表为空时不做任何操作
 */
static void __timer_schedule_next_event(struct vmm_timer_local_ctrl *tlcp)
{
    uint64_t           tstamp;
    vmm_timer_event_t *e;

    /* 定时器未启动或仍在处理事件时直接返回 */
    if ((tlcp->started == FALSE) || (tlcp->inprocess == TRUE)) {
        return;
    }

    /* 没有待处理事件时直接返回 */
    if (list_empty(&tlcp->event_list)) {
        return;
    }

    /* 取出活动事件列表中的第一个事件 */
    e          = list_entry(list_first(&tlcp->event_list), vmm_timer_event_t, active_head);

    /* 为第一个事件配置时钟芯片 */
    tlcp->curr = e;
    tstamp     = vmm_timer_timestamp();

    if (tstamp < e->expiry_tstamp) {
        tlcp->next_event = e->expiry_tstamp;
        vmm_clock_chip_program_event(tlcp->cc, tstamp, e->expiry_tstamp);
    } else {
        tlcp->next_event = tstamp;
        vmm_clock_chip_program_event(tlcp->cc, tstamp, tstamp);
    }
}

/**
 * @brief          停止一个活动的定时器事件
 *
 * @param[in]      ev 定时器事件指针
 *
 * @note           调用者必须持有 ev->active_lock；事件未处于活动
 *                 状态时直接返回
 */
static void __timer_event_stop(vmm_timer_event_t *ev)
{
    irq_flags_t                  flags;
    struct vmm_timer_local_ctrl *tlcp;

    if (!ev->active_state) {
        return;
    }

    tlcp = &per_cpu(tlc, ev->active_hcpu);

    vmm_write_lock_irq_save_lite(&tlcp->event_list_lock, flags);

    ev->active_state = FALSE;
    list_del(&ev->active_head);
    ev->expiry_tstamp = 0;

    vmm_write_unlock_irq_restore_lite(&tlcp->event_list_lock, flags);
}

/**
 * @brief          时钟芯片事件中断处理函数
 *
 * @param[in]      cc 时钟芯片结构体指针
 *
 * @note           运行在中断上下文；遍历并执行全部已到期的
 *                 活动事件，随后调度下一个事件，操作事件列表
 *                 时需要加锁保护
 */
static void timer_clock_chip_event_handler(vmm_clock_chip_t *cc)
{
    irq_flags_t                  flags;
    irq_flags_t                  flags1;
    vmm_timer_event_t           *e;
    struct vmm_timer_local_ctrl *tlcp = &this_cpu(tlc);

    vmm_read_lock_irq_save_lite(&tlcp->event_list_lock, flags);

    tlcp->inprocess = TRUE;

    /* 处理已到期的活动事件 */
    while (!list_empty(&tlcp->event_list)) {
        e = list_entry(list_first(&tlcp->event_list), vmm_timer_event_t, active_head);

        /* 当前时间戳 */
        if (e->expiry_tstamp <= vmm_timer_timestamp()) {
            /* 解锁事件列表以处理到期事件 */
            vmm_read_unlock_irq_restore_lite(&tlcp->event_list_lock, flags);
            /* 清空当前 CPU 的事件指针 */
            tlcp->curr = NULL;
            /* 停止已到期的活动事件 */
            vmm_spin_lock_irq_save_lite(&e->active_lock, flags1);
            __timer_event_stop(e);
            vmm_spin_unlock_irq_restore_lite(&e->active_lock, flags1);
            /* 调用事件处理函数 */
            e->handler(e);
            /* 重新加锁事件列表 */
            vmm_read_lock_irq_save_lite(&tlcp->event_list_lock, flags);
        } else {
            /* 没有更多到期事件 */
            break;
        }
    }

    tlcp->inprocess = FALSE;

    /* 调度下一个定时器事件 */
    __timer_schedule_next_event(tlcp);

    vmm_read_unlock_irq_restore_lite(&tlcp->event_list_lock, flags);
}

/**
 * @brief          检查定时器事件是否处于活动（等待触发）状态
 *
 * @param[in]      ev 定时器事件指针
 *
 * @return         TRUE 表示事件活动中；参数为空时返回 FALSE
 */
bool vmm_timer_event_pending(vmm_timer_event_t *ev)
{
    bool        ret;
    irq_flags_t flags;

    if (!ev) {
        return FALSE;
    }

    vmm_spin_lock_irq_save_lite(&ev->active_lock, flags);
    ret = ev->active_state;
    vmm_spin_unlock_irq_restore_lite(&ev->active_lock, flags);

    return ret;
}

/**
 * @brief          获取定时器事件的到期时间戳
 *
 * @param[in]      ev 定时器事件指针
 *
 * @return         事件到期的时间戳（纳秒）；参数为空时返回 0
 */
uint64_t vmm_timer_event_expiry_time(vmm_timer_event_t *ev)
{
    uint64_t    exp_time;
    irq_flags_t flags;

    if (!ev) {
        return FALSE;
    }

    vmm_spin_lock_irq_save_lite(&ev->active_lock, flags);
    exp_time = ev->expiry_tstamp;
    vmm_spin_unlock_irq_restore_lite(&ev->active_lock, flags);

    return exp_time;
}

/**
 * @brief          启动定时器事件（可返回计算出的到期时间戳）
 *
 * @param[in]      ev               定时器事件指针
 * @param[in]      duration_nsecs   相对当前的超时时长（纳秒）
 * @param[out]     ret_expiry_tstamp 可选，回写事件到期时间戳
 *
 * @return         VMM_OK 表示启动成功；VMM_ERR_FAIL 表示 ev 为空
 *
 * @note           若事件已在活动中会先停止旧事件，再按到期时间
 *                 升序插入当前 CPU 的事件列表；事件在当前 CPU
 *                 上触发
 */
int vmm_timer_event_start2(vmm_timer_event_t *ev, uint64_t duration_nsecs, uint64_t *ret_expiry_tstamp)
{
    uint32_t                     host_cpu;
    uint64_t                     tstamp;
    bool                         found_pos = FALSE;
    irq_flags_t                  flags;
    irq_flags_t                  flags1;
    vmm_timer_event_t           *e = NULL;
    struct vmm_timer_local_ctrl *tlcp;

    if (!ev) {
        return VMM_ERR_FAIL;
    }

    host_cpu = vmm_smp_processor_id();
    tlcp     = &per_cpu(tlc, host_cpu);
    tstamp   = vmm_timer_timestamp();

    vmm_spin_lock_irq_save_lite(&ev->active_lock, flags);

    __timer_event_stop(ev);

    ev->expiry_tstamp  = tstamp + duration_nsecs;
    ev->duration_nsecs = duration_nsecs;
    ev->active_state   = TRUE;
    ev->active_hcpu    = host_cpu;

    if (ret_expiry_tstamp) {
        *ret_expiry_tstamp = ev->expiry_tstamp;
    }

    vmm_write_lock_irq_save_lite(&tlcp->event_list_lock, flags1);

    list_for_each_entry(e, &tlcp->event_list, active_head)
    {
        if (ev->expiry_tstamp < e->expiry_tstamp) {
            found_pos = TRUE;
            break;
        }
    }

    if (!found_pos) {
        list_add_tail(&ev->active_head, &tlcp->event_list);
    } else {
        list_add_tail(&ev->active_head, &e->active_head);
    }

    __timer_schedule_next_event(tlcp);

    vmm_write_unlock_irq_restore_lite(&tlcp->event_list_lock, flags1);

    vmm_spin_unlock_irq_restore_lite(&ev->active_lock, flags);

    return VMM_OK;
}

/**
 * @brief          以原有超时时长重新启动定时器事件
 *
 * @param[in]      ev 定时器事件指针
 *
 * @return         VMM_OK 表示重启成功；VMM_ERR_FAIL 表示 ev 为空
 *
 * @note           使用事件上次启动时记录的 duration_nsecs 重新
 *                 计时
 */
int vmm_timer_event_restart(vmm_timer_event_t *ev)
{
    if (!ev) {
        return VMM_ERR_FAIL;
    }

    return vmm_timer_event_start(ev, ev->duration_nsecs);
}

/**
 * @brief          停止一个定时器事件
 *
 * @param[in]      ev 定时器事件指针
 *
 * @return         VMM_OK 表示停止成功（事件本就不活动也返回
 *                 VMM_OK）；VMM_ERR_FAIL 表示 ev 为空
 */
int vmm_timer_event_stop(vmm_timer_event_t *ev)
{
    irq_flags_t flags;

    if (!ev) {
        return VMM_ERR_FAIL;
    }

    vmm_spin_lock_irq_save_lite(&ev->active_lock, flags);

    __timer_event_stop(ev);

    vmm_spin_unlock_irq_restore_lite(&ev->active_lock, flags);

    return VMM_OK;
}

/**
 * @brief          检查当前 CPU 的定时器是否已启动
 *
 * @return         TRUE 表示已启动；否则返回 FALSE
 */
bool vmm_timer_started(void)
{
    return this_cpu(tlc).started;
}

/**
 * @brief          启动当前 CPU 的定时器
 *
 * @note           把时钟芯片切换为单次触发模式，并以
 *                 min_delta_ns 作为首次事件间隔进行编程
 */
void vmm_timer_start(void)
{
    uint64_t                     tstamp;
    struct vmm_timer_local_ctrl *tlcp = &this_cpu(tlc);

    vmm_clock_chip_set_mode(tlcp->cc, VMM_CLOCKCHIP_MODE_ONESHOT);

    tstamp           = vmm_timer_timestamp();

    tlcp->next_event = tstamp + tlcp->cc->min_delta_ns;

    tlcp->started    = TRUE;

    vmm_clock_chip_program_event(tlcp->cc, tstamp, tlcp->next_event);
}

/**
 * @brief          停止当前 CPU 的定时器
 *
 * @note           把时钟芯片切换为关闭模式并清除启动标志，
 *                 事件列表中的活动事件仍会保留
 */
void vmm_timer_stop(void)
{
    struct vmm_timer_local_ctrl *tlcp = &this_cpu(tlc);

    vmm_clock_chip_set_mode(tlcp->cc, VMM_CLOCKCHIP_MODE_SHUTDOWN);

    tlcp->started = FALSE;
}

/**
 * @brief          CPU 热插拔启动回调：初始化目标 CPU 的本地定时器
 *
 * @param[in]      cpu_hotplug CPU 热插拔通知器指针
 * @param[in]      cpu         正在启动的 CPU 编号
 *
 * @return         VMM_OK 表示成功；VMM_ERR_NODEV 表示没有可用时钟
 *                 芯片；否则返回时间计数器初始化错误码
 */
static int timer_startup(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    int                          rc;
    struct vmm_timer_local_ctrl *tlcp = &per_cpu(tlc, cpu);

    /* 清空定时器控制结构 */
    memset(tlcp, 0, sizeof(*tlcp));

    /* 初始化当前 CPU 的事件状态 */
    tlcp->started   = FALSE;
    tlcp->inprocess = FALSE;

    /* 初始化当前 CPU 的当前事件指针 */
    tlcp->curr      = NULL;

    /* 初始化当前 CPU 的事件列表 */
    INIT_RW_LOCK(&tlcp->event_list_lock);
    INIT_LIST_HEAD(&tlcp->event_list);

    /* 为当前主机 CPU 绑定合适的时钟芯片 */
    tlcp->cc = vmm_clock_chip_bind_best(cpu);

    if (!tlcp->cc) {
        vmm_printf("%s: No clockchip for CPU%d\n", __func__, cpu);
        return VMM_ERR_NODEV;
    }

    /* 更新时钟芯片的事件处理函数 */
    vmm_clock_chip_set_event_handler(tlcp->cc, &timer_clock_chip_event_handler);

    /* 初始化从 CPU 的时间计数器包装，使所有 CPU 上
     * 可见的时间戳保持一致
     */
    if ((rc = vmm_timecounter_init(&tlcp->tc, ref_tc.cs, vmm_timecounter_read(&ref_tc)))) {
        return rc;
    }

    return VMM_OK;
}

static vmm_cpu_hotplug_notify_t timer_cpu_hotplug = {
    .name    = "TIMER",
    .state   = VMM_CPU_HOTPLUG_STATE_TIMER,
    .startup = timer_startup,
};

/**
 * @brief          初始化定时器子系统
 *
 * @return         VMM_OK 表示初始化成功；VMM_ERR_NODEV 表示没有
 *                 可用时钟源；否则返回时间计数器或 CPU 热插拔
 *                 注册的错误码
 *
 * @note           以评级最高的时钟源建立参考时间计数器，保证
 *                 所有 CPU 的时间戳基准一致；各 CPU 的本地定时器
 *                 资源在热插拔启动回调中初始化
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int __init vmm_timer_init(void)
{
    int                rc;
    vmm_clocksource_t *cs;

    /* 查找合适的时钟源 */
    if (!(cs = vmm_clocksource_best())) {
        vmm_printf("%s: No clocksource found\n", __func__);
        return VMM_ERR_NODEV;
    }

    /* 初始化参考时间计数器 */
    if ((rc = vmm_timecounter_init(&ref_tc, cs, 0))) {
        return rc;
    }

    /* 启动参考时间计数器 */
    if ((rc = vmm_timecounter_start(&ref_tc))) {
        return rc;
    }

    /* 注册 CPU 热插拔通知器 */
    return vmm_cpu_hotplug_register(&timer_cpu_hotplug, TRUE);
}
