/**
 * Copyright (c) 2013 Jean-Christophe Dubois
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
 * @file cpu_atomic64.c
 * @author Jean-Christophe Dubois <jcd@tribudubois.net>
 * @brief ARM 架构相关的 64 位原子操作实现
 *
 * @details 基于 ARMv7 的 ldrexd/strexd 独占访问指令实现 64 位原子变量的
 *          读写、加减、交换与比较交换，需要 SMP 语义的场景额外插入内存屏障。
 *
 * derived from linux/arch/arm/include/asm/atomic.h
 *
 *  Copyright (C) 1996 Russell King.
 *  Copyright (C) 2002 Deep Blue Solutions Ltd.
 */

#include <arch_atomic64.h>
#include <arch_barrier.h>
#include <arch_cpu_irq.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_types.h>

/**
 * @brief 原子读取 64 位原子变量的值
 *
 * @param atom 指向 64 位原子变量的指针
 * @return 读取到的 64 位值
 *
 * @details 通过 ldrexd 指令以独占（exclusive）方式读取低 32 位与高 32 位。
 */
uint64_t __lock arch_atomic64_read(atomic64_t *atom)
{
    uint64_t result;

    __asm__ __volatile__("@ atomic64_read\n"
                         "	ldrexd    %0, %H0, [%1]"
                         : "=&r"(result)
                         : "r"(&atom->counter), "Qo"(atom->counter));

    return result;
}

/**
 * @brief 原子写入 64 位原子变量
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要写入的 64 位值
 *
 * @details 采用 ldrexd/strexd 独占读出—写回循环，若写入期间原子变量被
 *          其他处理器修改（strexd 返回非零）则重试，直至写入成功。
 */
void __lock arch_atomic64_write(atomic64_t *atom, uint64_t value)
{
    uint64_t tmp;

    __asm__ __volatile__("@ atomic64_write\n"
                         "1:	ldrexd  %0, %H0, [%2]\n"
                         "	strexd  %0, %3, %H3, [%2]\n"
                         "	teq     %0, #0\n"
                         "	bne     1b"
                         : "=&r"(tmp), "=Qo"(atom->counter)
                         : "r"(&atom->counter), "r"(value)
                         : "cc");
}

/**
 * @brief 原子地将指定值加到 64 位原子变量上
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要累加的 64 位值
 *
 * @details 通过 ldrexd 读出、adds/adc 进位累加、strexd 写回，独占写回
 *          失败时重试；累加结果不返回。
 */
void __lock arch_atomic64_add(atomic64_t *atom, uint64_t value)
{
    uint64_t result;
    uint64_t tmp;

    __asm__ __volatile__("@ atomic64_add\n"
                         "1:	ldrexd  %0, %H0, [%3]\n"
                         "	adds    %0, %0, %4\n"
                         "	adc     %H0, %H0, %H4\n"
                         "	strexd  %1, %0, %H0, [%3]\n"
                         "	teq     %1, #0\n"
                         "	bne     1b"
                         : "=&r"(result), "=&r"(tmp), "+Qo"(atom->counter)
                         : "r"(&atom->counter), "r"(value)
                         : "cc");
}

/**
 * @brief 原子地从 64 位原子变量中减去指定值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要减去的 64 位值
 *
 * @details 通过 ldrexd 读出、subs/sbc 借位相减、strexd 写回，独占写回
 *          失败时重试；相减结果不返回。
 */
void __lock arch_atomic64_sub(atomic64_t *atom, uint64_t value)
{
    uint64_t result;
    uint64_t tmp;

    __asm__ __volatile__("@ atomic64_sub\n"
                         "1:	ldrexd  %0, %H0, [%3]\n"
                         "	subs    %0, %0, %4\n"
                         "	sbc     %H0, %H0, %H4\n"
                         "	strexd  %1, %0, %H0, [%3]\n"
                         "	teq     %1, #0\n"
                         "	bne     1b"
                         : "=&r"(result), "=&r"(tmp), "+Qo"(atom->counter)
                         : "r"(&atom->counter), "r"(value)
                         : "cc");
}

/**
 * @brief 原子累加到 64 位原子变量并返回累加后的新值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要累加的 64 位值
 * @return 累加后的 64 位新值
 *
 * @details 前后各插入一次 SMP 内存屏障，保证其他处理器的访存在累加
 *          之前/之后完成。
 */
uint64_t __lock arch_atomic64_add_return(atomic64_t *atom, uint64_t value)
{
    uint64_t result;
    uint64_t tmp;

    arch_smp_mb();

    __asm__ __volatile__("@ atomic64_add_return\n"
                         "1:	ldrexd  %0, %H0, [%3]\n"
                         "	adds    %0, %0, %4\n"
                         "	adc     %H0, %H0, %H4\n"
                         "	strexd  %1, %0, %H0, [%3]\n"
                         "	teq     %1, #0\n"
                         "	bne     1b"
                         : "=&r"(result), "=&r"(tmp), "+Qo"(atom->counter)
                         : "r"(&atom->counter), "r"(value)
                         : "cc");

    arch_smp_mb();

    return result;
}

/**
 * @brief 原子相减 64 位原子变量并返回相减后的新值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要减去的 64 位值
 * @return 相减后的 64 位新值
 *
 * @details 前后各插入一次 SMP 内存屏障，保证其他处理器的访存在相减
 *          之前/之后完成。
 */
uint64_t __lock arch_atomic64_sub_return(atomic64_t *atom, uint64_t value)
{
    uint64_t result;
    uint64_t tmp;

    arch_smp_mb();

    __asm__ __volatile__("@ atomic64_sub_return\n"
                         "1:	ldrexd  %0, %H0, [%3]\n"
                         "	subs    %0, %0, %4\n"
                         "	sbc     %H0, %H0, %H4\n"
                         "	strexd  %1, %0, %H0, [%3]\n"
                         "	teq     %1, #0\n"
                         "	bne     1b"
                         : "=&r"(result), "=&r"(tmp), "+Qo"(atom->counter)
                         : "r"(&atom->counter), "r"(value)
                         : "cc");

    arch_smp_mb();

    return result;
}

/**
 * @brief 原子交换 64 位原子变量的值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param newval 要写入的新值
 * @return 交换前的旧值
 *
 * @details 循环执行 ldrexd/strexd，直到独占写回成功为止。
 */
uint64_t __lock arch_atomic64_xchg(atomic64_t *atom, uint64_t newval)
{
    uint64_t previous;
    uint64_t res;

    do {
        __asm__ __volatile__("@ atomic64_xchg\n"
                             "ldrexd		%1, %H1, [%3]\n"
                             "mov		%0, #0\n"
                             "strexd		%0, %4, %H4, [%3]"
                             : "=&r"(res), "=&r"(previous), "+Qo"(atom->counter)
                             : "r"(&atom->counter), "r"(newval)
                             : "cc");
    } while (res);

    return previous;
}

/**
 * @brief 原子比较并交换 64 位原子变量的值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param oldval 期望的旧值（低 32 位与高 32 位都需匹配）
 * @param newval 比较成功时写入的新值
 * @return 比较时的当前值：等于 oldval 说明已写入 newval，否则原子变量保持不变
 *
 * @details 通过 ldrexd 与条件 strexdeq 实现，独占写回因竞争失败时重试。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
uint64_t __lock arch_atomic64_cmpxchg(atomic64_t *atom, uint64_t oldval, uint64_t newval)
{
    uint64_t previous;
    uint64_t res;

    do {
        __asm__ __volatile__("@ atomic64_cmpxchg\n"
                             "ldrexd		%1, %H1, [%3]\n"
                             "mov		%0, #0\n"
                             "teq		%1, %4\n"
                             "teqeq		%H1, %H4\n"
                             "strexdeq	%0, %5, %H5, [%3]"
                             : "=&r"(res), "=&r"(previous), "+Qo"(atom->counter)
                             : "r"(&atom->counter), "r"(oldval), "r"(newval)
                             : "cc");
    } while (res);

    return previous;
}
