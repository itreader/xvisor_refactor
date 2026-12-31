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
 * @file vmm_delay.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 软延迟接口
 *
 * @details 提供两类时间控制接口：vmm_*sleep() 通过等待队列定时器
 *          主动让出 CPU，vmm_*delay() 基于校准后的延时循环忙等待。
 *          延时循环参数在系统启动及 CPU 热插拔上线时校准。
 */
#ifndef _VMM_DELAY_H__
#define _VMM_DELAY_H__

#include <vmm_types.h>

/**
 * @brief 微秒级睡眠
 *
 * 基于等待队列定时器实现，睡眠期间当前 VCPU 被挂起。
 *
 * @param usecs 睡眠的微秒数
 */
void vmm_usleep(uint64_t usecs);

/**
 * @brief 毫秒级睡眠
 *
 * 基于等待队列定时器实现，睡眠期间当前 VCPU 被挂起。
 *
 * @param msecs 睡眠的毫秒数
 */
void vmm_msleep(uint64_t msecs);

/**
 * @brief 秒级睡眠
 *
 * 基于等待队列定时器实现，睡眠期间当前 VCPU 被挂起。
 *
 * @param secs 睡眠的秒数
 */
void vmm_ssleep(uint64_t secs);

/**
 * @brief 纳秒级忙等待延迟
 *
 * 基于校准后的延时循环忙等待，不休眠当前 VCPU。
 *
 * @param nsecs 延迟的纳秒数
 */
void vmm_ndelay(uint64_t nsecs);

/**
 * @brief 微秒级忙等待延迟
 *
 * 基于校准后的延时循环忙等待，不休眠当前 VCPU。
 *
 * @param usecs 延迟的微秒数
 */
void vmm_udelay(uint64_t usecs);

/**
 * @brief 毫秒级忙等待延迟
 *
 * 基于校准后的延时循环忙等待，不休眠当前 VCPU。
 *
 * @param msecs 延迟的毫秒数
 */
void vmm_mdelay(uint64_t msecs);

/**
 * @brief 秒级忙等待延迟
 *
 * 基于校准后的延时循环忙等待，不休眠当前 VCPU。
 *
 * @param secs 延迟的秒数
 */
void vmm_sdelay(uint64_t secs);

/**
 * @brief 估算指定 CPU 的频率（MHz）
 *
 * 根据该 CPU 已校准的“每微秒延时循环次数”换算。
 *
 * @param cpu CPU 编号
 * @return 估算的 CPU 频率（MHz）
 */
uint64_t vmm_delay_estimate_cpu_mhz(uint32_t cpu);

/**
 * @brief 估算指定 CPU 的频率（KHz）
 *
 * 根据该 CPU 已校准的“每毫秒延时循环次数”换算。
 *
 * @param cpu CPU 编号
 * @return 估算的 CPU 频率（KHz）
 */
uint64_t vmm_delay_estimate_cpu_khz(uint32_t cpu);

/**
 * @brief 重新校准当前 CPU 的延时循环参数
 *
 * 在关中断状态下测量执行 1000000 次延时循环的耗时，据此计算
 * 每纳秒、微秒、毫秒对应的循环次数。
 */
void vmm_delay_recaliberate(void);

/**
 * @brief 初始化软延迟子系统
 *
 * 注册 CPU 热插拔通知器，使每个 CPU 上线时重新校准延时循环参数。
 *
 * @return VMM_OK 表示成功；否则返回 CPU 热插拔通知器注册的错误码
 */
int vmm_delay_init(void);

#endif
