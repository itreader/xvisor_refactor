/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file arch_cpu_irq.h
 * @author Anup Patel (anup@branfault.org)
 * @brief 控制 CPU 中断（IRQ）的接口
 *
 * @details 通过 S 模式的 sstatus.SIE 位实现中断的全局使能、禁用、
 * 保存/恢复以及等待中断等操作。
 */
#ifndef _ARCH_CPU_IRQ_H__
#define _ARCH_CPU_IRQ_H__

#include <riscv_csr.h>
#include <vmm_types.h>

/**
 * @brief 为当前 CPU 初始化中断相关设置
 *
 * @return 成功返回 0，失败返回负值错误码
 */
int arch_cpu_irq_setup(void);

/** @brief 使能当前 CPU 中断
 *  原型：void arch_cpu_irq_enable(void);
 */
#define arch_cpu_irq_enable()  csr_set(CSR_SSTATUS, SSTATUS_SIE);

/** @brief 禁用当前 CPU 中断
 *  原型：void arch_cpu_irq_disable(void);
 */
#define arch_cpu_irq_disable() csr_clear(CSR_SSTATUS, SSTATUS_SIE)

/** @brief 检查当前 CPU 中断是否已禁用
 *  原型：bool arch_cpu_irq_disabled(void);
 */
#define arch_cpu_irq_disabled()                                                                                                                      \
    ({                                                                                                                                               \
        uint64_t __flgs = csr_read(CSR_SSTATUS);                                                                                                     \
        ((__flgs & SSTATUS_SIE) != 0) ? TRUE : FALSE;                                                                                                \
    })

/** @brief 保存当前中断标志并禁用中断
 *  原型：void arch_cpu_irq_save(irq_flags_t flags);
 */
#define arch_cpu_irq_save(flags)                                                                                                                     \
    do {                                                                                                                                             \
        (flags) = csr_read_clear(CSR_SSTATUS, SSTATUS_SIE);                                                                                          \
    } while (0)

/** @brief 恢复先前保存的中断标志
 *  原型：void arch_cpu_irq_restore(irq_flags_t flags);
 */
#define arch_cpu_irq_restore(flags)                                                                                                                  \
    do {                                                                                                                                             \
        csr_set(CSR_SSTATUS, (flags) & SSTATUS_SIE);                                                                                                 \
    } while (0)

/** @brief 等待中断到来（执行 WFI 指令）
 *  原型：void arch_cpu_wait_for_irq(void);
 */
#define arch_cpu_wait_for_irq()                                                                                                                      \
    do {                                                                                                                                             \
        __asm__ __volatile__("wfi");                                                                                                                 \
    } while (0)

#endif
