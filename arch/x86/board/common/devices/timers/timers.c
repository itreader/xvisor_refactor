/**
 * Copyright (c) 2012 Himanshu Chauhan.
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
 * @file timers.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief x86 系统定时器注册与初始化。
 */

#include <acpi.h>
#include <timers/timer.h>
#include <tsc.h>
#include <vmm_clock_chip.h>
#include <vmm_clocksource.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_stdio.h>
#include <vmm_types.h>
#include <vmm_wall_clock.h>

#if defined(CONFIG_LAPIC_TIMER)
#include <cpu_apic.h>
#endif

#if defined(CONFIG_HPET)
#include <timers/hpet.h>
#endif

struct x86_system_timer_ops sys_timer_ops = {NULL};

/**
 * @brief 初始化平台提供的系统时钟源
 *
 * @return 透传 sys_cs_init 回调的返回值（未注册时由 BUG_ON 断言）
 */
int __init arch_clocksource_init(void)
{
    int rc;

    BUG_ON(!sys_timer_ops.sys_cs_init);

    rc = sys_timer_ops.sys_cs_init();

    return rc;
}

/**
 * @brief 初始化平台提供的系统时钟片（时钟事件设备）
 *
 * @return 透传 sys_cc_init 回调的返回值（未注册时由 BUG_ON 断言）
 */
int __cpuinit arch_clock_chip_init(void)
{
    int rc;

    BUG_ON(!sys_timer_ops.sys_cc_init);

    rc = sys_timer_ops.sys_cc_init();

    return rc;
}

/**
 * @brief 注册平台系统定时器初始化回调
 *
 * @param ops 定时器操作集，拷入其时钟片与时钟源初始化回调到全局
 *            sys_timer_ops
 *
 * @note 仅拷贝回调指针到全局 sys_timer_ops，不拷贝其它字段
 */
void __init x86_register_system_timer_ops(struct x86_system_timer_ops *ops)
{
    sys_timer_ops.sys_cc_init = ops->sys_cc_init;
    sys_timer_ops.sys_cs_init = ops->sys_cs_init;
}

/**
 * @brief 按优先级初始化 x86 系统定时器
 *
 * @return HPET 或 LAPIC 定时器初始化成功返回 VMM_OK，两者均失败时返回
 *         最后一次尝试的错误码（未编译任何定时器时为 VMM_ERR_FAIL）
 *
 * @note CONFIG_HPET 下先试 hpet_init()，失败后在 CONFIG_LAPIC_TIMER
 *       下回退 lapic_timer_init()，任一成功即跳出
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
int __init x86_timer_init(void)
{
    int rv = VMM_ERR_FAIL;

#if defined(CONFIG_HPET)

    if ((rv = hpet_init()) == VMM_OK) {
        vmm_printf("HPET Init Succeeded!\n");
        goto _init_done;
    }

#endif

#if defined(CONFIG_LAPIC_TIMER)

    if ((rv = lapic_timer_init()) == VMM_OK) {
        vmm_printf("LAPIC timer init succeeded!\n");
        goto _init_done;
    }

#endif

_init_done:
    return rv;
}
