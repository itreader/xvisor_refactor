/**
 * Copyright (c) 2013 Sukanto Ghosh.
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
 * @file cpu_generic_timer.h
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief CPU specific functions for ARM architecture generic timers
 */

#ifndef __CPU_GENERIC_TIMER_H__
#define __CPU_GENERIC_TIMER_H__

#include <arch_barrier.h>
#include <cpu_inline_asm.h>
#include <generic_timer.h>
#include <vmm_stdio.h>
#include <vmm_types.h>

#define generic_timer_pcounter_read()  mrs(cntpct_el0)
#define generic_timer_vcounter_read()  mrs(cntvct_el0)

/* cntfrq_el0 is writeable by highest implemented EL.
 * We are running at EL2 and if EL3 is not implemented,
 * hypervisor can write to cntfrq_el0 */
#define generic_timer_freq_writeable() (!cpu_supports_el3())

/**
 * @brief 写 32 位通用定时器寄存器
 *
 * @param reg 通用定时器寄存器编号（GENERIC_TIMER_REG_* 之一）
 * @param val 待写入的 32 位值
 *
 * @details 按 reg 选择对应的 cntfrq_el0 / cnthctl_el2 / cntkctl_el1 /
 *          cnthp_* / cntp_* / cntv_* 寄存器执行 msr，末尾插入 isb 保证
 *          写入生效；reg 不属于已知寄存器时调用 vmm_panic()。
 */
static inline void generic_timer_reg_write(int reg, uint32_t val)
{
    switch (reg) {
        case GENERIC_TIMER_REG_FREQ:
            msr(cntfrq_el0, val);
            break;

        case GENERIC_TIMER_REG_HCTL:
            msr(cnthctl_el2, val);
            break;

        case GENERIC_TIMER_REG_KCTL:
            msr(cntkctl_el1, val);
            break;

        case GENERIC_TIMER_REG_HYP_CTRL:
            msr(cnthp_ctl_el2, val);
            break;

        case GENERIC_TIMER_REG_HYP_TVAL:
            msr(cnthp_tval_el2, val);
            break;

        case GENERIC_TIMER_REG_PHYS_CTRL:
            msr(cntp_ctl_el0, val);
            break;

        case GENERIC_TIMER_REG_PHYS_TVAL:
            msr(cntp_tval_el0, val);
            break;

        case GENERIC_TIMER_REG_VIRT_CTRL:
            msr(cntv_ctl_el0, val);
            break;

        case GENERIC_TIMER_REG_VIRT_TVAL:
            msr(cntv_tval_el0, val);
            break;

        default:
            vmm_panic("Trying to write invalid generic-timer register\n");
    }

    isb();
}

/**
 * @brief 读 32 位通用定时器寄存器
 *
 * @param reg 通用定时器寄存器编号（GENERIC_TIMER_REG_* 之一）
 * @return 对应寄存器读出的 32 位值；reg 不属于已知寄存器时调用 vmm_panic()
 */
static inline uint32_t generic_timer_reg_read(int reg)
{
    uint32_t val;

    switch (reg) {
        case GENERIC_TIMER_REG_FREQ:
            val = mrs(cntfrq_el0);
            break;

        case GENERIC_TIMER_REG_HCTL:
            val = mrs(cnthctl_el2);
            break;

        case GENERIC_TIMER_REG_KCTL:
            val = mrs(cntkctl_el1);
            break;

        case GENERIC_TIMER_REG_HYP_CTRL:
            val = mrs(cnthp_ctl_el2);
            break;

        case GENERIC_TIMER_REG_HYP_TVAL:
            val = mrs(cnthp_tval_el2);
            break;

        case GENERIC_TIMER_REG_PHYS_CTRL:
            val = mrs(cntp_ctl_el0);
            break;

        case GENERIC_TIMER_REG_PHYS_TVAL:
            val = mrs(cntp_tval_el0);
            break;

        case GENERIC_TIMER_REG_VIRT_CTRL:
            val = mrs(cntv_ctl_el0);
            break;

        case GENERIC_TIMER_REG_VIRT_TVAL:
            val = mrs(cntv_tval_el0);
            break;

        default:
            vmm_panic("Trying to read invalid generic-timer register\n");
    }

    return val;
}

/**
 * @brief 写 64 位通用定时器寄存器
 *
 * @param reg 通用定时器寄存器编号（HYP_CVAL / PHYS_CVAL / VIRT_CVAL / VIRT_OFF 之一）
 * @param val 待写入的 64 位值
 *
 * @details 按 reg 选择 cnthp_cval_el2 / cntp_cval_el0 / cntv_cval_el0 /
 *          cntvoff_el2 执行 msr，末尾插入 isb 保证写入生效；reg 非法时
 *          调用 vmm_panic()。
 */
static inline void generic_timer_reg_write64(int reg, uint64_t val)
{
    switch (reg) {
        case GENERIC_TIMER_REG_HYP_CVAL:
            msr(cnthp_cval_el2, val);
            break;

        case GENERIC_TIMER_REG_PHYS_CVAL:
            msr(cntp_cval_el0, val);
            break;

        case GENERIC_TIMER_REG_VIRT_CVAL:
            msr(cntv_cval_el0, val);
            break;

        case GENERIC_TIMER_REG_VIRT_OFF:
            msr(cntvoff_el2, val);
            break;

        default:
            vmm_panic("Trying to write invalid generic-timer register\n");
    }

    isb();
}

/**
 * @brief 读 64 位通用定时器寄存器
 *
 * @param reg 通用定时器寄存器编号（HYP_CVAL / PHYS_CVAL / VIRT_CVAL / VIRT_OFF 之一）
 * @return 对应寄存器读出的 64 位值；reg 不属于已知寄存器时调用 vmm_panic()
 */
static inline uint64_t generic_timer_reg_read64(int reg)
{
    uint64_t val;

    switch (reg) {
        case GENERIC_TIMER_REG_HYP_CVAL:
            val = mrs(cnthp_cval_el2);
            break;

        case GENERIC_TIMER_REG_PHYS_CVAL:
            val = mrs(cntp_cval_el0);
            break;

        case GENERIC_TIMER_REG_VIRT_CVAL:
            val = mrs(cntv_cval_el0);
            break;

        case GENERIC_TIMER_REG_VIRT_OFF:
            val = mrs(cntvoff_el2);
            break;

        default:
            vmm_panic("Trying to read invalid generic-timer register\n");
    }

    return val;
}

#define HAVE_GENERIC_TIMER_REGS_SAVE

/**
 * @brief 保存通用定时器硬件寄存器到定时器上下文（汇编实现）
 *
 * @param cntx 通用定时器上下文指针，实际类型为 struct generic_timer_context *
 *
 * @details 依次读出 cntp_ctl_el0、cntv_ctl_el0、cntkctl_el1、cntp_cval_el0、
 *          cntv_cval_el0 保存到上下文，再把物理与虚拟定时器的控制寄存器写为
 *          GENERIC_TIMER_CTRL_IT_MASK，屏蔽硬件定时器中断。
 */
void generic_timer_regs_save(void *cntx);

#define HAVE_GENERIC_TIMER_REGS_RESTORE

/**
 * @brief 从定时器上下文恢复通用定时器硬件寄存器（汇编实现）
 *
 * @param cntx 通用定时器上下文指针，实际类型为 struct generic_timer_context *
 *
 * @details 依次把上下文中的 cntvoff、cntp_cval、cntv_cval、cntkctl、cntp_ctl、
 *          cntv_ctl 写回对应系统寄存器，恢复客户机定时器状态。
 */
void generic_timer_regs_restore(void *cntx);

#endif /* __CPU_GENERIC_TIMER_H__ */
