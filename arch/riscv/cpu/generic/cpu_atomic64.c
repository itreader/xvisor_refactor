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
 * @file cpu_atomic64.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V 架构相关的 64 位同步机制
 *
 * @details 实现 64 位原子变量的读、写、加减、交换和比较交换操作。
 *          64 位平台直接使用 A 扩展的 amoadd.d 指令（内联汇编属于
 *          MISRA-C:2012 允许的偏离项）；32 位平台则通过关闭本地
 *          中断来保证操作在 hart 之间以及中断上下文中的原子性。
 */

#include <arch_atomic64.h>
#include <arch_barrier.h>
#include <arch_cpu_irq.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_types.h>

#include <riscv_lrsc.h>

/**
 * @brief 原子读取 64 位原子变量的值
 *
 * @param atom 指向 64 位原子变量的指针
 * @return 读取到的值
 *
 * @details 使用 volatile 访问避免编译器缓存该读取，读取后执行读内存屏障。
 */
uint64_t __lock arch_atomic64_read(atomic64_t *atom)
{
    uint64_t ret = (*(volatile long *)&atom->counter);
    arch_rmb();
    return ret;
}

/**
 * @brief 原子写入 64 位原子变量
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要写入的值
 *
 * @details 写入后执行写内存屏障。
 */
void __lock arch_atomic64_write(atomic64_t *atom, uint64_t value)
{
    atom->counter = value;
    arch_wmb();
}

/* 32 位平台：通过关闭本地中断保证 64 位读改写操作的原子性 */
#ifndef CONFIG_64BIT
/**
 * @brief 原子地把指定值加到 64 位原子变量上
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要累加的值
 */
void __lock arch_atomic64_add(atomic64_t *atom, uint64_t value)
{
    irq_flags_t flags;

    arch_cpu_irq_save(flags);
    atom->counter += value;
    arch_cpu_irq_restore(flags);
}

/**
 * @brief 原子地从 64 位原子变量中减去指定值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要减去的值
 */
void __lock arch_atomic64_sub(atomic64_t *atom, uint64_t value)
{
    irq_flags_t flags;

    arch_cpu_irq_save(flags);
    atom->counter -= value;
    arch_cpu_irq_restore(flags);
}

/**
 * @brief 原子累加并返回累加后的新值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要累加的值
 * @return 累加后的新值
 */
uint64_t __lock arch_atomic64_add_return(atomic64_t *atom, uint64_t value)
{
    uint64_t    temp;
    irq_flags_t flags;

    arch_cpu_irq_save(flags);
    atom->counter += value;
    temp = atom->counter;
    arch_cpu_irq_restore(flags);

    return temp;
}

/**
 * @brief 原子减法并返回减法后的新值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要减去的值
 * @return 减法后的新值
 */
uint64_t __lock arch_atomic64_sub_return(atomic64_t *atom, uint64_t value)
{
    uint64_t    temp;
    irq_flags_t flags;

    arch_cpu_irq_save(flags);
    atom->counter -= value;
    temp = atom->counter;
    arch_cpu_irq_restore(flags);

    return temp;
}

/**
 * @brief 原子交换 64 位原子变量的值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param newval 要写入的新值
 * @return 交换前的旧值
 */
uint64_t __lock arch_atomic64_xchg(atomic64_t *atom, uint64_t newval)
{
    uint64_t    previous;
    irq_flags_t flags;

    arch_cpu_irq_save(flags);
    previous      = atom->counter;
    atom->counter = newval;
    arch_cpu_irq_restore(flags);

    return previous;
}

/**
 * @brief 原子比较并交换 64 位原子变量的值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param oldval 期望的旧值
 * @param newval 比较成功时写入的新值
 * @return 操作前的旧值
 */
uint64_t __lock arch_atomic64_cmpxchg(atomic64_t *atom, uint64_t oldval, uint64_t newval)
{
    uint64_t    previous;
    irq_flags_t flags;

    arch_cpu_irq_save(flags);
    previous = atom->counter;

    if (previous == oldval) {
        atom->counter = newval;
    }

    arch_cpu_irq_restore(flags);

    return previous;
}
#else

/* 64 位平台：直接使用 A 扩展的原子指令，无需关中断 */

/**
 * @brief 原子地把指定值加到 64 位原子变量上
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要累加的值
 */
void __lock arch_atomic64_add(atomic64_t *atom, uint64_t value)
{
    __asm__ __volatile__("	amoadd.d zero, %1, %0" : "+A"(atom->counter) : "r"(value) : "memory");
}

/**
 * @brief 原子地从 64 位原子变量中减去指定值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要减去的值
 */
void __lock arch_atomic64_sub(atomic64_t *atom, uint64_t value)
{
    __asm__ __volatile__("	amoadd.d zero, %1, %0" : "+A"(atom->counter) : "r"(-value) : "memory");
}

/**
 * @brief 原子累加并返回累加后的新值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要累加的值
 * @return 累加后的新值
 *
 * @details amoadd.d.aqrl 返回的是累加前的旧值，因此需要再加上 value。
 */
uint64_t __lock arch_atomic64_add_return(atomic64_t *atom, uint64_t value)
{
    uint64_t ret;

    __asm__ __volatile__("	amoadd.d.aqrl  %1, %2, %0" : "+A"(atom->counter), "=r"(ret) : "r"(value) : "memory");

    return ret + value;
}

/**
 * @brief 原子减法并返回减法后的新值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要减去的值
 * @return 减法后的新值
 *
 * @details amoadd.d.aqrl 返回的是减法前的旧值，因此需要再减去 value。
 */
uint64_t __lock arch_atomic64_sub_return(atomic64_t *atom, uint64_t value)
{
    uint64_t ret;

    __asm__ __volatile__("	amoadd.d.aqrl  %1, %2, %0" : "+A"(atom->counter), "=r"(ret) : "r"(-value) : "memory");

    return ret - value;
}

/**
 * @brief 原子交换 64 位原子变量的值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param newval 要写入的新值
 * @return 交换前的旧值
 */
uint64_t __lock arch_atomic64_xchg(atomic64_t *atom, uint64_t newval)
{
    return xchg(&atom->counter, newval);
}

/**
 * @brief 原子比较并交换 64 位原子变量的值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param oldval 期望的旧值
 * @param newval 比较成功时写入的新值
 * @return 操作前的旧值
 */
uint64_t __lock arch_atomic64_cmpxchg(atomic64_t *atom, uint64_t oldval, uint64_t newval)
{
    return cmpxchg(&atom->counter, oldval, newval);
}
#endif
