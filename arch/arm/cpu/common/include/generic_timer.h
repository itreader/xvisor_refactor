/**
 * Copyright (c) 2012 Sukanto Ghosh.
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
 * @file generic_timer.h
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief API for ARM architecture generic timers
 */

#ifndef __GENERIC_TIMER_H__
#define __GENERIC_TIMER_H__

#define GENERIC_TIMER_HCTL_KERN_PCNT_EN      (1 << 0)
#define GENERIC_TIMER_HCTL_KERN_PTMR_EN      (1 << 1)

#define GENERIC_TIMER_CTRL_ENABLE            (1 << 0)
#define GENERIC_TIMER_CTRL_IT_MASK           (1 << 1)
#define GENERIC_TIMER_CTRL_IT_STAT           (1 << 2)

#define GENERIC_TIMER_CONTEXT_phys_timer_irq 0x0
#define GENERIC_TIMER_CONTEXT_virt_timer_irq 0x4
#define GENERIC_TIMER_CONTEXT_cntvoff        0x8
#define GENERIC_TIMER_CONTEXT_cntpcval       0x10
#define GENERIC_TIMER_CONTEXT_cntvcval       0x18
#define GENERIC_TIMER_CONTEXT_cntkctl        0x20
#define GENERIC_TIMER_CONTEXT_cntpctl        0x24
#define GENERIC_TIMER_CONTEXT_cntvctl        0x28

#ifndef __ASSEMBLY__

#include <vmm_compiler.h>
#include <vmm_timer.h>
#include <vmm_types.h>

enum {
    GENERIC_TIMER_REG_FREQ,
    GENERIC_TIMER_REG_HCTL,
    GENERIC_TIMER_REG_KCTL,
    GENERIC_TIMER_REG_HYP_CTRL,
    GENERIC_TIMER_REG_HYP_TVAL,
    GENERIC_TIMER_REG_HYP_CVAL,
    GENERIC_TIMER_REG_PHYS_CTRL,
    GENERIC_TIMER_REG_PHYS_TVAL,
    GENERIC_TIMER_REG_PHYS_CVAL,
    GENERIC_TIMER_REG_VIRT_CTRL,
    GENERIC_TIMER_REG_VIRT_TVAL,
    GENERIC_TIMER_REG_VIRT_CVAL,
    GENERIC_TIMER_REG_VIRT_OFF,
};

struct generic_timer_context {
    struct {
        uint32_t phys_timer_irq;
        uint32_t virt_timer_irq;
        uint64_t cntvoff;
        uint64_t cntpcval;
        uint64_t cntvcval;
        uint32_t cntkctl;
        uint32_t cntpctl;
        uint32_t cntvctl;
    } __packed;

    vmm_timer_event_t virt_ev;
    vmm_timer_event_t phys_ev;
};

/**
 * @brief 初始化虚拟 CPU 的通用定时器上下文
 *
 * @param vcpu_ptr 虚拟 CPU 指针
 * @param context 通用定时器上下文指针的地址；为空时分配并回填
 * @param phys_irq 物理定时器虚拟中断号
 * @param virt_irq 虚拟定时器虚拟中断号
 * @return 成功返回 VMM_OK；参数为空返回 VMM_ERR_INVALID；分配失败返回 VMM_ERR_NOMEM
 */
int generic_timer_vcpu_context_init(void *vcpu_ptr, void **context, uint32_t phys_irq, uint32_t virt_irq);

/**
 * @brief 反初始化并释放虚拟 CPU 的通用定时器上下文
 *
 * @param vcpu_ptr 虚拟 CPU 指针
 * @param context 通用定时器上下文指针的地址
 * @return 成功返回 VMM_OK；参数或上下文为空返回 VMM_ERR_INVALID
 */
int generic_timer_vcpu_context_deinit(void *vcpu_ptr, void **context);

/**
 * @brief 保存虚拟 CPU 的通用定时器上下文
 *
 * @param vcpu_ptr 虚拟 CPU 指针（未使用）
 * @param context 通用定时器上下文指针
 */
void generic_timer_vcpu_context_save(void *vcpu_ptr, void *context);

/**
 * @brief 恢复虚拟 CPU 的通用定时器上下文（前置阶段）
 *
 * @param vcpu_ptr 虚拟 CPU 指针
 * @param context 通用定时器上下文指针
 */
void generic_timer_vcpu_context_restore(void *vcpu_ptr, void *context);

/**
 * @brief 恢复虚拟 CPU 通用定时器上下文的后续处理
 *
 * @param vcpu_ptr 虚拟 CPU 指针
 * @param context 通用定时器上下文指针
 */
void generic_timer_vcpu_context_post_restore(void *vcpu_ptr, void *context);

#endif /* __ASSEMBLY__ */

#endif /* __GENERIC_TIMER_H__ */
