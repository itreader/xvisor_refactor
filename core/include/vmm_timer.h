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
 * @file vmm_timer.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 定时器子系统接口
 *
 * @details 每个主机 CPU 使用绑定的时钟芯片和本地时间计数器维护一个
 *          按到期时间排序的活动事件列表；事件在当前 CPU 上启动，由
 *          时钟芯片中断按顺序触发。
 */
#ifndef _VMM_TIMER_H__
#define _VMM_TIMER_H__

#include <libs/list.h>
#include <vmm_spinlocks.h>
#include <vmm_types.h>

struct vmm_timer_event;
typedef struct vmm_timer_event vmm_timer_event_t;

/**
 * @brief 定时器事件
 *
 * 描述一个待触发的定时事件；事件启动后挂入当前 CPU 的活动事件
 * 列表，由时钟芯片中断按到期时间顺序处理。
 */
struct vmm_timer_event {
    uint64_t expiry_tstamp;                    /**< 到期时间戳（纳秒） */
    uint64_t duration_nsecs;                   /**< 启动时指定的相对超时时长（纳秒），供 restart 使用 */
    void (*handler)(struct vmm_timer_event *); /**< 到期处理函数，在定时器中断上下文调用 */
    void *private;                             /**< 私有数据，透传给处理函数 */
    vmm_spinlock_t active_lock;                /**< 保护事件活动状态的自旋锁 */
    bool           active_state;               /**< 事件是否已启动且尚未触发 */
    double_list_t  active_head;                /**< 挂入所属 CPU 活动事件列表的链表节点 */
    uint32_t       active_hcpu;                /**< 事件启动时所在的主机 CPU 编号 */
};

/**
 * @brief 初始化定时器事件
 *
 * @param ev 定时器事件指针
 * @param _hndl 到期处理函数
 * @param _private 透传给处理函数的私有数据
 */
#define INIT_TIMER_EVENT(ev, _hndl, _private)                                                                                                        \
    do {                                                                                                                                             \
        (ev)->expiry_tstamp  = 0;                                                                                                                    \
        (ev)->duration_nsecs = 0;                                                                                                                    \
        (ev)->handler        = _hndl;                                                                                                                \
        (ev)->private        = _private;                                                                                                             \
        INIT_SPIN_LOCK(&(ev)->active_lock);                                                                                                          \
        INIT_LIST_HEAD(&(ev)->active_head);                                                                                                          \
        (ev)->active_state = FALSE;                                                                                                                  \
        (ev)->active_hcpu  = 0;                                                                                                                      \
    } while (0)

/**
 * @brief 定时器事件静态初始化器
 *
 * @param ev 定时器事件变量名
 * @param _hndl 到期处理函数
 * @param _private 透传给处理函数的私有数据
 */
#define __TIMER_EVENT_INITIALIZER(ev, _hndl, _private)                                                                                               \
    {                                                                                                                                                \
        .expiry_tstamp = 0, .duration_nsecs = 0, .handler = _hndl, .private = _private, .active_lock = __SPINLOCK_INITIALIZER((ev).active_lock),     \
        .active_head = {&(ev).head, &(ev).head}, .active_state = FALSE, .active_hcpu = 0,                                                            \
    }

/**
 * @brief 定义并初始化一个定时器事件变量
 *
 * @param ev 定时器事件变量名
 * @param _hndl 到期处理函数
 * @param _private 透传给处理函数的私有数据
 */
#define DECLARE_TIMER_EVENT(ev, _hndl, _private) vmm_timer_event_t ev = __TIMER_EVENT_INITIALIZER(ev, _hndl, _private)

/**
 * @brief 获取当前 CPU 定时器时钟源的频率
 *
 * @return 时钟源频率（Hz）；时钟源不存在时返回 0
 */
uint32_t vmm_timer_clocksource_frequency(void);

/**
 * @brief 获取当前 CPU 定时器时钟芯片的频率
 *
 * @return 时钟芯片频率（Hz）；未绑定时钟芯片时返回 0
 */
uint32_t vmm_timer_clock_chip_frequency(void);

/**
 * @brief 检查定时器事件是否已启动且尚未触发
 *
 * @param ev 定时器事件
 * @return 事件处于活动状态返回 TRUE；ev 为 NULL 或事件未启动
 *         返回 FALSE
 */
bool vmm_timer_event_pending(vmm_timer_event_t *ev);

/**
 * @brief 获取定时器事件的到期时间戳
 *
 * @param ev 定时器事件
 * @return 到期时间戳（纳秒）；ev 为 NULL 时返回 0
 */
uint64_t vmm_timer_event_expiry_time(vmm_timer_event_t *ev);

/**
 * @brief 启动定时器事件（可返回到期时间戳）
 *
 * 若事件已处于活动状态会先停止旧事件，再按到期时间升序插入当前
 * CPU 的活动事件列表，并重新调度时钟芯片；事件在当前 CPU 上触发。
 *
 * @param ev 定时器事件
 * @param duration_nsecs 相对当前时间的超时时长（纳秒）
 * @param ret_expiry_tstamp 到期时间戳输出指针；可为 NULL
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 ev 为 NULL
 */
int vmm_timer_event_start2(vmm_timer_event_t *ev, uint64_t duration_nsecs, uint64_t *ret_expiry_tstamp);

/**
 * @brief 启动定时器事件
 *
 * @param ev 定时器事件
 * @param duration_nsecs 相对当前时间的超时时长（纳秒）
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 ev 为 NULL
 */
static inline int vmm_timer_event_start(vmm_timer_event_t *ev, uint64_t duration_nsecs)
{
    return vmm_timer_event_start2(ev, duration_nsecs, NULL);
}

/**
 * @brief 以事件上次启动时的超时时长重新启动定时器事件
 *
 * @param ev 定时器事件
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 ev 为 NULL
 */
int vmm_timer_event_restart(vmm_timer_event_t *ev);

/**
 * @brief 停止定时器事件
 *
 * @param ev 定时器事件
 * @return VMM_OK 表示成功（事件本就不活动时也返回 VMM_OK）；
 *         VMM_ERR_FAIL 表示 ev 为 NULL
 */
int vmm_timer_event_stop(vmm_timer_event_t *ev);

/**
 * @brief 将时钟周期数转换为纳秒
 *
 * @param cycles 相对时间起点 0 的时钟周期数（按当前时钟源的掩码截断）
 * @return 换算得到的纳秒数
 */
uint64_t vmm_timer_cycles_to_ns(uint64_t cycles);

/**
 * @brief 将绝对周期时刻转换为相对当前时间的纳秒差
 *
 * @param cycles 目标时刻的绝对时钟周期计数值
 * @return 从当前时刻到目标时刻的纳秒差；目标不晚于当前时刻时返回 0
 */
uint64_t vmm_timer_delta_cycles_to_ns(uint64_t cycles);

/**
 * @brief 读取当前 CPU 的定时器时间戳
 *
 * @return 当前时间戳（纳秒）
 */
uint64_t vmm_timer_timestamp(void);

#if defined(CONFIG_PROFILE)
/**
 * @brief 读取性能分析专用的定时器时间戳
 *
 * 读取时不更新时间计数器状态，避免性能分析导致系统挂死。
 *
 * @return 当前时间戳（纳秒）
 */
uint64_t vmm_timer_timestamp_for_profile(void);
#endif

/**
 * @brief 检查当前 CPU 的定时器是否已启动
 *
 * @return 已启动返回 TRUE，否则返回 FALSE
 */
bool vmm_timer_started(void);

/**
 * @brief 启动当前 CPU 的定时器
 *
 * 把时钟芯片切换为单次触发模式，并以 min_delta_ns 作为首次事件
 * 间隔进行编程。
 */
void vmm_timer_start(void);

/**
 * @brief 停止当前 CPU 的定时器
 *
 * 把时钟芯片切换为关闭模式并清除启动标志；活动事件列表中的事件
 * 仍会保留。
 */
void vmm_timer_stop(void);

/**
 * @brief 初始化定时器子系统
 *
 * 以评级最高的时钟源建立参考时间计数器，保证各 CPU 的时间戳基准
 * 一致；各 CPU 的本地定时器在 CPU 热插拔启动回调中初始化。
 *
 * @return VMM_OK 表示成功；VMM_ERR_NODEV 表示没有可用时钟源；
 *         否则返回时间计数器或 CPU 热插拔注册的错误码
 */
int vmm_timer_init(void);

#endif
