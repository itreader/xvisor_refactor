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
 * @file brd_pic.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief board specific progammable interrupt contoller
 */

#include <arch_host_irq.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_host_irq.h>

#if CONFIG_LOCAL_APIC
#include <cpu_apic.h>
#endif

/**
 * @brief 获取当前活动的主机中断号（中断活动回调）
 *
 * x86 无级联中断控制器，APIC 向量号与主机中断号一一对应，
 * 因此直接返回 cpu_irq_no；prev_irq 仅为其它平台的级联扫描而设，
 * 此处忽略。
 *
 * @param cpu_irq_no CPU 本地（APIC 向量）中断号
 * @param prev_irq 上一次已处理的主机中断号（x86 下未使用）
 * @return 下一个待处理的主机中断号，即 cpu_irq_no 本身
 */
static uint32_t x86_active_irq(uint32_t cpu_irq_no, uint32_t prev_irq)
{
    return cpu_irq_no;
}

/**
 * @brief 初始化本板的主机中断控制器
 *
 * 启用本地 APIC 配置时先执行 apic_init()，随后把 x86_active_irq()
 * 注册为中断活动号回调。
 *
 * @return 固定返回 VMM_OK
 */
int __cpuinit arch_host_irq_init(void)
{
#if CONFIG_LOCAL_APIC
    apic_init();
#endif

    vmm_host_irq_set_active_callback(x86_active_irq);

    return VMM_OK;
}
