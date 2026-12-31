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
 * @file cpu_generic_timer.h
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief CPU specific functions for ARM architecture generic timers
 */

#ifndef __CPU_GENERIC_TIMER_H__
#define __CPU_GENERIC_TIMER_H__

#include <arch_barrier.h>
#include <cpu_inline_asm.h>
#include <vmm_types.h>

#define generic_timer_pcounter_read()  read_cntpct()
#define generic_timer_vcounter_read()  read_cntvct()

/* If security extension is not implemented hypervisor can write to cntfrq */
#define generic_timer_freq_writeable() (!cpu_supports_securex())

/**
 * @brief 写 32 位通用定时器寄存器
 *
 * @param reg 寄存器编号（GENERIC_TIMER_REG_* 之一）
 * @param val 要写入的值
 *
 * @details 按编号分发写入 CNTFRQ/CNTHCTL/CNTKCTL/物理、虚拟及 Hyp 定时器的
 *          控制与 TVAL 寄存器，完成后执行 isb()；编号非法时触发 panic。
 */
static inline void generic_timer_reg_write(int reg, uint32_t val)
{
    switch (reg) {
        case GENERIC_TIMER_REG_FREQ:
            write_cntfrq(val);
            break;

        case GENERIC_TIMER_REG_HCTL:
            write_cnthctl(val);
            break;

        case GENERIC_TIMER_REG_KCTL:
            write_cntkctl(val);
            break;

        case GENERIC_TIMER_REG_HYP_CTRL:
            write_cnthp_ctl(val);
            break;

        case GENERIC_TIMER_REG_HYP_TVAL:
            write_cnthp_tval(val);
            break;

        case GENERIC_TIMER_REG_PHYS_CTRL:
            write_cntp_ctl(val);
            break;

        case GENERIC_TIMER_REG_PHYS_TVAL:
            write_cntp_tval(val);
            break;

        case GENERIC_TIMER_REG_VIRT_CTRL:
            write_cntv_ctl(val);
            break;

        case GENERIC_TIMER_REG_VIRT_TVAL:
            write_cntv_tval(val);
            break;

        default:
            vmm_panic("Trying to write invalid generic-timer register\n");
    }

    isb();
}

/**
 * @brief 读 32 位通用定时器寄存器
 *
 * @param reg 寄存器编号（GENERIC_TIMER_REG_* 之一）
 * @return 指定寄存器的当前值（编号非法时触发 panic，不会返回）
 */
static inline uint32_t generic_timer_reg_read(int reg)
{
    uint32_t val;

    switch (reg) {
        case GENERIC_TIMER_REG_FREQ:
            val = read_cntfrq();
            break;

        case GENERIC_TIMER_REG_HCTL:
            val = read_cnthctl();
            break;

        case GENERIC_TIMER_REG_KCTL:
            val = read_cntkctl();
            break;

        case GENERIC_TIMER_REG_HYP_CTRL:
            val = read_cnthp_ctl();
            break;

        case GENERIC_TIMER_REG_HYP_TVAL:
            val = read_cnthp_tval();
            break;

        case GENERIC_TIMER_REG_PHYS_CTRL:
            val = read_cntp_ctl();
            break;

        case GENERIC_TIMER_REG_PHYS_TVAL:
            val = read_cntp_tval();
            break;

        case GENERIC_TIMER_REG_VIRT_CTRL:
            val = read_cntv_ctl();
            break;

        case GENERIC_TIMER_REG_VIRT_TVAL:
            val = read_cntv_tval();
            break;

        default:
            vmm_panic("Trying to read invalid generic-timer register\n");
    }

    return val;
}

/**
 * @brief 写 64 位通用定时器寄存器
 *
 * @param reg 寄存器编号（HYP_CVAL/PHYS_CVAL/VIRT_CVAL/VIRT_OFF 之一）
 * @param val 要写入的值
 *
 * @details 按编号分发写入 Hyp/物理/虚拟定时器的比较值 CNT*_CVAL 或虚拟
 *          计数器偏移 CNTVOFF，完成后执行 isb()；编号非法时触发 panic。
 */
static inline void generic_timer_reg_write64(int reg, uint64_t val)
{
    switch (reg) {
        case GENERIC_TIMER_REG_HYP_CVAL:
            write_cnthp_cval(val);
            break;

        case GENERIC_TIMER_REG_PHYS_CVAL:
            write_cntp_cval(val);
            break;

        case GENERIC_TIMER_REG_VIRT_CVAL:
            write_cntv_cval(val);
            break;

        case GENERIC_TIMER_REG_VIRT_OFF:
            write_cntvoff(val);
            break;

        default:
            vmm_panic("Trying to write invalid generic-timer register\n");
    }

    isb();
}

/**
 * @brief 读 64 位通用定时器寄存器
 *
 * @param reg 寄存器编号（HYP_CVAL/PHYS_CVAL/VIRT_CVAL/VIRT_OFF 之一）
 * @return 指定寄存器的当前值（编号非法时触发 panic，不会返回）
 *
 * @note 疑点：PHYS_CVAL 分支当前读取的是物理定时器 TVAL（read_cntp_tval）
 *       而非比较值 CVAL，与写路径 generic_timer_reg_write64 不对称。
 */
static inline uint64_t generic_timer_reg_read64(int reg)
{
    uint64_t val;

    switch (reg) {
        case GENERIC_TIMER_REG_HYP_CVAL:
            val = read_cnthp_cval();
            break;

        case GENERIC_TIMER_REG_PHYS_CVAL:
            val = read_cntp_tval();
            break;

        case GENERIC_TIMER_REG_VIRT_CVAL:
            val = read_cntv_cval();
            break;

        case GENERIC_TIMER_REG_VIRT_OFF:
            val = read_cntvoff();
            break;

        default:
            vmm_panic("Trying to read invalid generic-timer register\n");
    }

    return val;
}

#define HAVE_GENERIC_TIMER_REGS_SAVE

/**
 * @brief 将通用定时器硬件寄存器保存到上下文（汇编实现）
 *
 * @param cntx 通用定时器上下文（struct generic_timer_context）指针
 *
 * @details 保存 CNTpCTL、CNTvCTL、CNTKCTL 及物理/虚拟比较值 CNTpCVAL、
 *          CNTvCVAL，随后置位物理与虚拟定时器控制的 IT_MASK 屏蔽硬件
 *          定时器中断。
 */
void generic_timer_regs_save(void *cntx);

#define HAVE_GENERIC_TIMER_REGS_RESTORE

/**
 * @brief 从上下文恢复通用定时器硬件寄存器（汇编实现）
 *
 * @param cntx 通用定时器上下文（struct generic_timer_context）指针
 *
 * @details 依次恢复 CNTVOFF、物理/虚拟比较值 CNTpCVAL/CNTvCVAL、CNTKCTL
 *          以及控制寄存器 CNTpCTL、CNTvCTL。
 */
void generic_timer_regs_restore(void *cntx);

#endif /* __CPU_GENERIC_TIMER_H__ */
