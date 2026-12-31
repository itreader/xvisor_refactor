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
 * @file vmm_delay.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 软延迟子系统实现
 */

#include <arch_cpu.h>
#include <arch_delay.h>
#include <libs/mathlib.h>
#include <vmm_cpu_hotplug.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>
#include <vmm_waitqueue.h>

static uint64_t loops_per_msec[CONFIG_CPU_COUNT];
static uint64_t loops_per_usec[CONFIG_CPU_COUNT];
static uint64_t loops_per_nsec[CONFIG_CPU_COUNT];

/**
 * @brief          纳秒级睡眠（基于等待队列定时器实现）
 *
 * @param[in]      nsecs 睡眠的纳秒数
 *
 * @note           底层超时将返回 VMM_ERR_TIMEDOUT（表示正常睡满）；
 *                 出现其它错误码时打印告警并触发 WARN_ON
 */
static void nanosec_sleep(uint64_t nsecs)
{
    int              rc;
    vmm_wait_queue_t wait_queue;

    INIT_WAITQUEUE(&wait_queue, NULL);

    rc = vmm_waitqueue_sleep_timeout(&wait_queue, &nsecs);

    if (rc != VMM_ERR_TIMEDOUT) {
        vmm_printf("%s: sleep timeout failed (error %d)\n", __func__, rc);
        WARN_ON(1);
    }
}

/**
 * @brief          微秒级睡眠
 *
 * @param[in]      usecs 睡眠的微秒数
 */
void vmm_usleep(uint64_t usecs)
{
    nanosec_sleep((uint64_t)usecs * 1000ULL);
}

/**
 * @brief          毫秒级睡眠
 *
 * @param[in]      msecs 睡眠的毫秒数
 */
void vmm_msleep(uint64_t msecs)
{
    nanosec_sleep((uint64_t)msecs * 1000000ULL);
}

/**
 * @brief          秒级睡眠
 *
 * @param[in]      secs 睡眠的秒数
 */
void vmm_ssleep(uint64_t secs)
{
    nanosec_sleep((uint64_t)secs * 1000000000ULL);
}

/**
 * @brief          纳秒级延迟（忙等待）
 *
 * @param[in]      nsecs 延迟的纳秒数
 *
 * @note           基于校准后的延时循环参数忙等待，不休眠 CPU
 */
void vmm_ndelay(uint64_t nsecs)
{
    uint64_t    lpnsec;
    irq_flags_t flags;

    arch_cpu_irq_save(flags);
    lpnsec = loops_per_nsec[vmm_smp_processor_id()];
    arch_cpu_irq_restore(flags);

    arch_delay_loop(nsecs * lpnsec);
}

/**
 * @brief          微秒级延迟（忙等待）
 *
 * @param[in]      usecs 延迟的微秒数
 *
 * @note           基于校准后的延时循环参数忙等待，不休眠 CPU
 */
void vmm_udelay(uint64_t usecs)
{
    uint64_t    lpusec;
    irq_flags_t flags;

    arch_cpu_irq_save(flags);
    lpusec = loops_per_usec[vmm_smp_processor_id()];
    arch_cpu_irq_restore(flags);

    arch_delay_loop(usecs * lpusec);
}

/**
 * @brief          毫秒级延迟（忙等待）
 *
 * @param[in]      msecs 延迟的毫秒数
 *
 * @note           基于校准后的延时循环参数忙等待，不休眠 CPU
 */
void vmm_mdelay(uint64_t msecs)
{
    uint64_t    lpmsec;
    irq_flags_t flags;

    arch_cpu_irq_save(flags);
    lpmsec = loops_per_msec[vmm_smp_processor_id()];
    arch_cpu_irq_restore(flags);

    arch_delay_loop(msecs * lpmsec);
}

/**
 * @brief          秒级延迟（忙等待）
 *
 * @param[in]      secs 延迟的秒数
 *
 * @note           基于校准后的延时循环参数忙等待，不休眠 CPU
 */
void vmm_sdelay(uint64_t secs)
{
    uint32_t    i;
    uint64_t    lpmsec;
    irq_flags_t flags;

    arch_cpu_irq_save(flags);
    lpmsec = loops_per_msec[vmm_smp_processor_id()];
    arch_cpu_irq_restore(flags);

    for (i = 0; i < secs; i++) {
        arch_delay_loop(1000 * lpmsec);
    }
}

/**
 * @brief          估算指定 CPU 的频率（MHz）
 *
 * @param[in]      cpu CPU 编号
 *
 * @return         估算的 CPU 频率（MHz）
 */
uint64_t vmm_delay_estimate_cpu_mhz(uint32_t cpu)
{
    return arch_delay_loop_cycles(loops_per_usec[cpu]);
}

/**
 * @brief          估算指定 CPU 的频率（KHz）
 *
 * @param[in]      cpu CPU 编号
 *
 * @return         估算的 CPU 频率（KHz）
 */
uint64_t vmm_delay_estimate_cpu_khz(uint32_t cpu)
{
    return arch_delay_loop_cycles(loops_per_msec[cpu]);
}

/**
 * @brief          重新校准本 CPU 的延时循环参数
 *
 * @note           在关中断状态下测量执行 1000000 次延时循环的耗时，
 *                 据此计算每纳秒/微秒/毫秒对应的循环次数
 */
void vmm_delay_recaliberate(void)
{
    uint64_t    nsecs;
    uint64_t    tstamp;
    irq_flags_t flags;
    uint32_t    cpu = vmm_smp_processor_id();

    arch_cpu_irq_save(flags);

    tstamp = vmm_timer_timestamp();

    arch_delay_loop(1000000);

    nsecs               = vmm_timer_timestamp() - tstamp;

    loops_per_nsec[cpu] = udiv64(1000000ULL, nsecs);
    loops_per_usec[cpu] = udiv64(1000ULL * 1000000ULL, nsecs);
    loops_per_msec[cpu] = udiv64(1000000ULL * 1000000ULL, nsecs);

    arch_cpu_irq_restore(flags);
}

/**
 * @brief          CPU 热插拔启动回调：重新校准本 CPU 的延时循环参数
 *
 * @param[in]      cpu_hotplug CPU 热插拔通知结构体
 * @param[in]      cpu         CPU 编号
 *
 * @return         始终返回 VMM_OK
 */
static int delay_startup(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    vmm_delay_recaliberate();

    return VMM_OK;
}

static vmm_cpu_hotplug_notify_t delay_cpu_hotplug = {
    .name    = "DELAY",
    .state   = VMM_CPU_HOTPLUG_STATE_DELAY,
    .startup = delay_startup,
};

/**
 * @brief          初始化延迟子系统
 *
 * @return         VMM_OK 表示成功；其它为错误码
 *
 * @note           注册 CPU 热插拔通知，以便每个 CPU 上线时校准延时循环参数
 */
int __init vmm_delay_init(void)
{
    uint32_t i;

    /* Clear everything */
    for (i = 0; i < CONFIG_CPU_COUNT; i++) {
        loops_per_msec[i] = 0;
        loops_per_usec[i] = 0;
    }

    /* Setup hotplug notifier */
    return vmm_cpu_hotplug_register(&delay_cpu_hotplug, TRUE);
}
