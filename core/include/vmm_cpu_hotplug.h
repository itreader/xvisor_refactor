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
 * @file vmm_cpu_hotplug.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief CPU 热插拔通知器接口
 *
 * @details 各子系统注册通知器并声明自己所属的热插拔状态。CPU 上线时按
 *          状态升序调用 startup 回调，下线时按状态降序调用 teardown 回调，
 *          从而保证子系统按依赖顺序初始化和拆除。
 */

#ifndef __VMM_CPU_HOTPLUG_H__
#define __VMM_CPU_HOTPLUG_H__

#include <libs/list.h>
#include <vmm_limits.h>
#include <vmm_types.h>

/**
 * @brief CPU 热插拔状态
 *
 * 枚举值按 CPU 上线过程中子系统初始化的先后顺序排列。
 */
enum vmm_cpu_hotplug_states {
    VMM_CPU_HOTPLUG_STATE_OFFLINE = 0,   /**< CPU 离线（初始状态） */
    VMM_CPU_HOTPLUG_STATE_HOST_IRQ,      /**< 主机中断控制器初始化阶段 */
    VMM_CPU_HOTPLUG_STATE_CLOCKSOURCE,   /**< 时钟源初始化阶段 */
    VMM_CPU_HOTPLUG_STATE_CLOCKCHIP,     /**< 时钟芯片（定时器硬件）初始化阶段 */
    VMM_CPU_HOTPLUG_STATE_TIMER,         /**< Hypervisor 定时器初始化阶段 */
    VMM_CPU_HOTPLUG_STATE_DELAY,         /**< 软延迟校准阶段 */
    VMM_CPU_HOTPLUG_STATE_SMP_SYNC_IPI,  /**< 同步 IPI 初始化阶段 */
    VMM_CPU_HOTPLUG_STATE_SCHEDULER,     /**< 调度器初始化阶段 */
    VMM_CPU_HOTPLUG_STATE_SMP_ASYNC_IPI, /**< 异步 IPI 初始化阶段 */
    VMM_CPU_HOTPLUG_STATE_WORKQUEUE      /**< 工作队列初始化阶段 */
};

/** @brief CPU 完全在线状态（高于所有通知器状态） */
#define VMM_CPU_HOTPLUG_STATE_ONLINE U32_MAX

struct vmm_cpu_hotplug_notify;
typedef struct vmm_cpu_hotplug_notify vmm_cpu_hotplug_notify_t;

/**
 * @brief CPU 热插拔通知器
 *
 * 描述一个子系统在 CPU 上线/下线时的回调及其所属状态。
 */
struct vmm_cpu_hotplug_notify {
    /* Private */
    double_list_t               head; /**< 通知器链表节点（由热插拔框架维护） */
    /* Public */
    enum vmm_cpu_hotplug_states state;                                   /**< 通知器所属的热插拔状态 */
    char                        name[VMM_FIELD_NAME_SIZE];               /**< 通知器名称 */
    int (*startup)(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu); /**< CPU 上线回调，参数为通知器和目标 CPU；返回 0 表示成功 */
    int (*teardown)(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu); /**< CPU 下线回调，参数为通知器和目标 CPU；返回 0 表示成功 */
};

/**
 * @brief 获取指定 CPU 的热插拔状态
 *
 * @param cpu CPU 编号
 * @return 当前状态值（enum vmm_cpu_hotplug_states 之一或
 *         VMM_CPU_HOTPLUG_STATE_ONLINE）；cpu 不是可能 CPU 时返回 OFFLINE
 */
uint32_t vmm_cpu_hotplug_get_state(uint32_t cpu);

/**
 * @brief 设置当前 CPU 的热插拔状态并触发相应回调
 *
 * @param state 目标状态值
 * @return VMM_OK 表示成功；否则返回首个失败的通知器回调错误码
 *
 * @details 状态升高时按注册顺序调用 startup 回调，状态降低时按注册逆序
 *          调用 teardown 回调；无论回调是否失败，当前 CPU 的状态最终都会
 *          更新为 state。
 */
int vmm_cpu_hotplug_set_state(uint32_t state);

/**
 * @brief 注册 CPU 热插拔通知器
 *
 * @param cpu_hotplug 通知器指针
 * @param invoke_startup 为 TRUE 时对已达到通知器状态的 CPU 调用 startup 回调
 * @return 成功返回 VMM_OK；参数为空或 state 不大于 OFFLINE 返回
 *         VMM_ERR_INVALID；通知器已注册返回 VMM_ERR_EXIST
 *
 * @details 通知器按 state 升序插入链表；invoke_startup 为 TRUE 时，当前 CPU
 *          直接调用 startup，其它在线 CPU 通过异步 IPI 调用。
 */
int vmm_cpu_hotplug_register(vmm_cpu_hotplug_notify_t *cpu_hotplug, bool invoke_startup);

/**
 * @brief 注销 CPU 热插拔通知器
 *
 * @param cpu_hotplug 通知器指针
 * @return 成功返回 VMM_OK；参数为空返回 VMM_ERR_INVALID；通知器未注册
 *         返回 VMM_ERR_NOTAVAIL
 *
 * @note 注销仅把通知器从链表移除，不会调用其 teardown 回调。
 */
int vmm_cpu_hotplug_unregister(vmm_cpu_hotplug_notify_t *cpu_hotplug);

/**
 * @brief 初始化 CPU 热插拔子系统
 *
 * @return 始终返回 VMM_OK
 *
 * @details 将每个可能 CPU 的热插拔状态初始化为
 *          VMM_CPU_HOTPLUG_STATE_OFFLINE。
 */
int vmm_cpu_hotplug_init(void);

#endif /* __VMM_CPU_HOTPLUG_H__ */
