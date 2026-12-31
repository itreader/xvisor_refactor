/**
 * Copyright (c) 2012 Anup Patel.
 * Copyright (c) 2013 Himanshu Chauhan.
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
 * @author Anup Patel (anup@brainfault.org)
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 *
 * @brief 控制 CPU 中断（IRQ）开关与标志位的接口
 *
 * @details 以 inline 函数和宏给出 x86 上中断上下文的操作原语：
 *          pushf/popf 负责保存与恢复 RFLAGS，sti/cli 负责开启与关闭可屏蔽
 *          中断，hlt 用于空转等待中断；arch_irqs_disabled_flags() 依据
 *          X86_EFLAGS_IF 位判断给定标志位下中断是否被屏蔽。
 *          位定义见 processor_flags.h，中断控制器初始化由 arch_cpu_irq_setup()
 *          的各平台实现（见 arch/x86/cpu/common/apic.c 等）完成。
 */
#ifndef _ARCH_CPU_IRQ_H__
#define _ARCH_CPU_IRQ_H__

#include <processor_flags.h>
#include <vmm_types.h>

/**
 * @brief 读取并保存当前 EFLAGS 内容
 *
 * @return 保存下来的标志位（RFLAGS）值
 */
static inline uint64_t __arch_save_flags(void)
{
    uint64_t flags;
    __asm__ __volatile("pushf; pop %0"
                       : "=rm"(flags)
                       : /* no inputs */
                       : "memory");

    return flags;
}

/**
 * @brief 将指定标志位恢复到 EFLAGS
 *
 * @param flags 先前由 __arch_save_flags 保存的标志位值
 */
static inline void __arch_restore_flags(uint64_t flags)
{
    __asm__ __volatile__("push %0; popf"
                         : /* no output */
                         : "g"(flags)
                         : "memory", "cc");
}

#ifndef __ASSEMBLY__ /* 以下 C 内联函数不参与汇编源文件编译 */
/**
 * @brief 根据给定的标志位值判断中断是否被屏蔽
 *
 * @param flags 待检查的标志位值
 * @return 中断被屏蔽时返回真（1），可响应时返回假（0）
 */
static inline int arch_irqs_disabled_flags(uint64_t flags)
{
    return (!(flags & X86_EFLAGS_IF));
}
#endif /* __ASSEMBLY__ */

/**
 * @brief 初始化当前 CPU 的中断控制器/IRQ 相关状态
 *
 * @return 初始化成功返回 VMM_OK，否则返回相应错误码
 */
int arch_cpu_irq_setup(void);

/**
 * @brief 开启可屏蔽中断（sti）
 *
 * @note 接口原型为 void arch_cpu_irq_enable(void);，此处以宏实现。
 */
#define arch_cpu_irq_enable()                                                                                                                        \
    do {                                                                                                                                             \
        __asm__ __volatile__("sti\n\t" ::: "memory");                                                                                                \
    } while (0)

/**
 * @brief 关闭可屏蔽中断（cli）
 *
 * @note 接口原型为 void arch_cpu_irq_disable(void);，此处以宏实现。
 */
#define arch_cpu_irq_disable()                                                                                                                       \
    do {                                                                                                                                             \
        __asm__ __volatile__("cli\n\t" ::: "memory");                                                                                                \
    } while (0)

/**
 * @brief 查询当前中断是否处于关闭状态
 *
 * @return 关闭时返回非 0，开启时返回 0（由 arch_irqs_disabled_flags 判定）
 * @note 待完善（FIXME）：接口原型为 bool arch_cpu_irq_disabled(void);，
 *       此处以语句宏实现，会额外读取一次 EFLAGS。
 */
#define arch_cpu_irq_disabled()                                                                                                                      \
    ({                                                                                                                                               \
        uint64_t flags = __arch_save_flags();                                                                                                        \
        uint32_t df    = arch_irqs_disabled_flags(flags);                                                                                            \
        df;                                                                                                                                          \
    })

/**
 * @brief 保存当前中断标志并关闭可屏蔽中断
 *
 * @param flags 调用者提供的变量，用于存放 __arch_save_flags() 读回的 RFLAGS
 * @note 待完善（FIXME）：接口原型为 void arch_cpu_irq_save(irq_flags_t flags);，
 *       宏要求 flags 是可赋值的左值。
 */
#define arch_cpu_irq_save(flags)                                                                                                                     \
    do {                                                                                                                                             \
        (flags) = __arch_save_flags();                                                                                                               \
        arch_cpu_irq_disable();                                                                                                                      \
    } while (0)

/**
 * @brief 恢复先前保存的中断标志
 *
 * @param flags 由 arch_cpu_irq_save() 保存下来的 RFLAGS 值
 * @note 待完善（FIXME）：接口原型为 void arch_cpu_irq_restore(irq_flags_t flags);，
 *       实现只调用 __arch_restore_flags()，会把 flags 中的全部位一次写回 EFLAGS。
 */
#define arch_cpu_irq_restore(flags)                                                                                                                  \
    do {                                                                                                                                             \
        __arch_restore_flags(flags);                                                                                                                 \
    } while (0)

/**
 * @brief 让 CPU 进入停机态等待中断（hlt）
 *
 * @note 待完善（FIXME）：接口原型为 void arch_cpu_wait_for_irq(void);，
 *       该宏末尾带分号，不能用于 if/else 单语句位置。
 */
#define arch_cpu_wait_for_irq() asm volatile("hlt\n");

#endif /* _ARCH_CPU_IRQ_H__ */
