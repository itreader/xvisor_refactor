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
 * @file cpu_atomic.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V 架构相关的原子操作实现
 *
 * @details 基于 RV32/RV64 的 A 扩展指令实现原子读写、加减、交换和
 *          比较交换操作，并通过内存屏障保证 SMP 环境下的访问顺序。
 *          内联汇编属于 MISRA-C:2012 明确允许的偏离项。
 */

#include <arch_atomic.h>
#include <arch_barrier.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_types.h>

#include <riscv_lrsc.h>

/**
 * @brief 原子读取 32 位原子变量的值
 *
 * @param atom 指向原子变量的指针
 * @return 读取到的值
 */
long __lock arch_atomic_read(atomic_t *atom)
{
    long ret = atom->counter;
    arch_rmb();
    return ret;
}

/**
 * @brief 原子写入 32 位原子变量
 *
 * @param atom 指向原子变量的指针
 * @param value 要写入的值
 */
void __lock arch_atomic_write(atomic_t *atom, long value)
{
    atom->counter = value;
    arch_wmb();
}

/**
 * @brief 原子地将指定值加到原子变量上
 *
 * @param atom 指向原子变量的指针
 * @param value 要累加的值
 */
void __lock arch_atomic_add(atomic_t *atom, long value)
{
    __asm__ __volatile__("	amoadd.w zero, %1, %0" : "+A"(atom->counter) : "r"(value) : "memory");
}

/**
 * @brief 原子地从原子变量中减去指定值
 *
 * @param atom 指向原子变量的指针
 * @param value 要减去的值
 */
void __lock arch_atomic_sub(atomic_t *atom, long value)
{
    __asm__ __volatile__("	amoadd.w zero, %1, %0" : "+A"(atom->counter) : "r"(-value) : "memory");
}

/**
 * @brief 原子累加并返回累加前的旧值加新值
 *
 * @param atom 指向原子变量的指针
 * @param value 要累加的值
 * @return 累加后的新值
 */
long __lock arch_atomic_add_return(atomic_t *atom, long value)
{
    long ret;

    __asm__ __volatile__("	amoadd.w.aqrl  %1, %2, %0" : "+A"(atom->counter), "=r"(ret) : "r"(value) : "memory");

    return ret + value;
}

/**
 * @brief 原子减法并返回减法后的新值
 *
 * @param atom 指向原子变量的指针
 * @param value 要减去的值
 * @return 减法后的新值
 */
long __lock arch_atomic_sub_return(atomic_t *atom, long value)
{
    long ret;

    __asm__ __volatile__("	amoadd.w.aqrl  %1, %2, %0" : "+A"(atom->counter), "=r"(ret) : "r"(-value) : "memory");

    return ret - value;
}

/**
 * @brief 原子交换原子变量的值
 *
 * @param atom 指向原子变量的指针
 * @param newval 要写入的新值
 * @return 交换前的旧值
 */
long __lock arch_atomic_xchg(atomic_t *atom, long newval)
{
    return xchg(&atom->counter, newval);
}

/**
 * @brief 原子比较并交换原子变量的值
 *
 * @param atom 指向原子变量的指针
 * @param oldval 期望的旧值
 * @param newval 比较成功时写入的新值
 * @return 操作前的旧值
 */
long __lock arch_atomic_cmpxchg(atomic_t *atom, long oldval, long newval)
{
    return cmpxchg(&atom->counter, oldval, newval);
}
