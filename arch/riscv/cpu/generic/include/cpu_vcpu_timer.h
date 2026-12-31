/**
 * Copyright (c) 2019 Western Digital Corporation or its affiliates.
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
 * @file cpu_vcpu_timer.h
 * @author Atish Patra (atish.patra@wdc.com)
 * @brief 虚拟 CPU 定时器接口
 *
 * @details 管理客户机的虚拟定时器：维护下一次触发周期与时间偏移
 *          （htimedelta）；Sstc 扩展可用时直接使用 vstimecmp CSR，
 *          否则借助宿主定时器事件向客户机注入定时器中断。
 */

#ifndef _CPU_VCPU_TIMER_H__
#define _CPU_VCPU_TIMER_H__

#include <vmm_types.h>

struct vmm_vcpu;
typedef struct vmm_vcpu vmm_vcpu_t;

/**
 * @brief 判断虚拟 VS 定时器是否已到期
 *
 * @param vcpu 目标虚拟 CPU
 * @return 已到期（需要注入中断）返回 true，否则返回 false
 */
bool cpu_vcpu_timer_vs_irq(vmm_vcpu_t *vcpu);

/**
 * @brief 获取虚拟 VS 定时器的下一次触发周期
 *
 * @param vcpu 目标虚拟 CPU
 * @return 下一次触发时刻的 time 计数值
 */
uint64_t cpu_vcpu_timer_vs_cycle(vmm_vcpu_t *vcpu);

/**
 * @brief 按已保存的触发周期重新启动虚拟 VS 定时器
 *
 * @param vcpu 目标虚拟 CPU
 */
void cpu_vcpu_timer_vs_restart(vmm_vcpu_t *vcpu);

/**
 * @brief 设置虚拟 VS 定时器的下一次触发周期并重启
 *
 * @param vcpu 目标虚拟 CPU
 * @param next_vs_cycle 下一次触发时刻的 time 计数值
 */
void cpu_vcpu_timer_vs_start(vmm_vcpu_t *vcpu, uint64_t next_vs_cycle);

/**
 * @brief 为客户机编程定时器
 *
 * @param vcpu 目标虚拟 CPU
 * @param next_cycle 下一次定时器触发的 time 计数值
 *
 * @details Sstc 扩展可用时直接写 vstimecmp；否则启动宿主定时器事件，
 *          到期后向客户机注入定时器中断。
 */
void cpu_vcpu_timer_start(vmm_vcpu_t *vcpu, uint64_t next_cycle);

/**
 * @brief 更新定时器时间偏移并同步嵌套定时器状态
 *
 * @param vcpu 目标虚拟 CPU
 * @param nested_virt 是否切换到嵌套虚拟化状态
 *
 * @details 更新 htimedelta；Sstc 可用时还会在嵌套虚拟化开启/关闭时
 *          交换或恢复 vstimecmp，并同步对应的宿主定时器事件。
 */
void cpu_vcpu_timer_delta_update(vmm_vcpu_t *vcpu, bool nested_virt);

/**
 * @brief 保存客户机定时器状态
 *
 * @param vcpu 目标虚拟 CPU
 */
void cpu_vcpu_timer_save(vmm_vcpu_t *vcpu);

/**
 * @brief 恢复客户机定时器状态
 *
 * @param vcpu 目标虚拟 CPU
 */
void cpu_vcpu_timer_restore(vmm_vcpu_t *vcpu);

/**
 * @brief 复位客户机定时器状态
 *
 * @param vcpu 目标虚拟 CPU
 */
void cpu_vcpu_timer_reset(vmm_vcpu_t *vcpu);

/**
 * @brief 初始化客户机定时器
 *
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx 错误码
 */
int cpu_vcpu_timer_init(vmm_vcpu_t *vcpu);

/**
 * @brief 释放客户机定时器资源
 *
 * @param vcpu 目标虚拟 CPU
 */
void cpu_vcpu_timer_deinit(vmm_vcpu_t *vcpu);

#endif
