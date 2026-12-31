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
 * @file cpu_atomic64.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief ARM specific 64 bits synchronization mechanisms.
 *
 * derived from linux/arch/arm64/include/asm/atomic.h
 *
 * Copyright (C) 1996 Russell King.
 * Copyright (C) 2002 Deep Blue Solutions Ltd.
 * Copyright (C) 2012 ARM Ltd.
 *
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
 * @details 以 volatile long 指针按 AArch64 下的完整宽度直接读取 counter，
 *          未插入显式内存屏障。
 */
uint64_t __lock arch_atomic64_read(atomic64_t *atom)
{
    return (*(volatile long *)&atom->counter);
}

/**
 * @brief 原子写入 64 位原子变量
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要写入的 64 位值
 *
 * @details 单次赋值即可保证 64 位访问的原子性，未插入显式内存屏障。
 */
void __lock arch_atomic64_write(atomic64_t *atom, uint64_t value)
{
    atom->counter = value;
}

/**
 * @brief 原子地将指定值加到 64 位原子变量上
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要累加的 64 位值
 *
 * @details 以 ldxr/stxr 独占读出—写回循环完成 64 位（X 寄存器）累加，
 *          独占写回失败（stxr 返回非零）时重试；结果不返回。
 */
void __lock arch_atomic64_add(atomic64_t *atom, uint64_t value)
{
    uint64_t result, tmp;

    asm volatile("// atomic64_add\n"
                 "1:	ldxr	%0, %2\n"
                 "	add	%0, %0, %3\n"
                 "	stxr	%w1, %0, %2\n"
                 "	cbnz	%w1, 1b"
                 : "=&r"(result), "=&r"(tmp), "+Q"(atom->counter)
                 : "Ir"(value)
                 : "cc");
}

/**
 * @brief 原子地从 64 位原子变量中减去指定值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要减去的 64 位值
 *
 * @details 以 ldxr/stxr 独占读出—写回循环完成 64 位（X 寄存器）相减，
 *          独占写回失败时重试；结果不返回。
 */
void __lock arch_atomic64_sub(atomic64_t *atom, uint64_t value)
{
    uint64_t result, tmp;

    asm volatile("// atomic64_sub\n"
                 "1:	ldxr	%0, %2\n"
                 "	sub	%0, %0, %3\n"
                 "	stxr	%w1, %0, %2\n"
                 "	cbnz	%w1, 1b"
                 : "=&r"(result), "=&r"(tmp), "+Q"(atom->counter)
                 : "Ir"(value)
                 : "cc");
}

/**
 * @brief 原子累加到 64 位原子变量并返回累加后的新值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要累加的 64 位值
 * @return 累加后的 64 位新值
 *
 * @details 使用 ldaxr/stlxr 带 acquire/release 语义的 64 位独占读改循环，
 *          写回失败时重试，并将 memory 列为易变项以防编译器跨调用重排。
 */
uint64_t __lock arch_atomic64_add_return(atomic64_t *atom, uint64_t value)
{
    uint64_t result, tmp;

    asm volatile("// atomic64_add_return\n"
                 "1:	ldaxr	%0, %2\n"
                 "	add	%0, %0, %3\n"
                 "	stlxr	%w1, %0, %2\n"
                 "	cbnz	%w1, 1b"
                 : "=&r"(result), "=&r"(tmp), "+Q"(atom->counter)
                 : "Ir"(value)
                 : "cc", "memory");

    return result;
}

/**
 * @brief 原子相减 64 位原子变量并返回相减后的新值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要减去的 64 位值
 * @return 相减后的 64 位新值
 *
 * @details 使用 ldaxr/stlxr 带 acquire/release 语义的 64 位独占读改循环，
 *          写回失败时重试，并将 memory 列为易变项以防编译器跨调用重排。
 */
uint64_t __lock arch_atomic64_sub_return(atomic64_t *atom, uint64_t value)
{
    uint64_t result, tmp;

    asm volatile("// atomic64_sub_return\n"
                 "1:	ldaxr	%0, %2\n"
                 "	sub	%0, %0, %3\n"
                 "	stlxr	%w1, %0, %2\n"
                 "	cbnz	%w1, 1b"
                 : "=&r"(result), "=&r"(tmp), "+Q"(atom->counter)
                 : "Ir"(value)
                 : "cc", "memory");

    return result;
}

/**
 * @brief 原子交换 64 位原子变量的值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param newval 要写入的 64 位新值
 * @return 交换前的 64 位旧值
 *
 * @details 以 ldaxr 取出旧值、stlxr 写入 newval，独占写回失败时整轮重试，
 *          直至写入成功。
 */
uint64_t __lock arch_atomic64_xchg(atomic64_t *atom, uint64_t newval)
{
    uint64_t previous;
    uint64_t res;

    asm volatile("// atomic64_xchg\n"
                 "1:	ldaxr	%1, %2\n"
                 "	stlxr	%w0, %3, %2\n"
                 "	cbnz	%w0, 1b\n"
                 : "=&r"(res), "=&r"(previous), "+Q"(atom->counter)
                 : "r"(newval)
                 : "cc", "memory");

    return previous;
}

/**
 * @brief 原子比较并交换 64 位原子变量的值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param oldval 期望的 64 位旧值
 * @param newval 比较成功时写入的 64 位新值
 * @return 操作前读到的 64 位当前值（比较失败时即为实际旧值）
 *
 * @details 以 ldaxr 读出当前值并与 oldval 比较：相等时用 stlxr 写入
 *          newval（写回失败则整轮重试），不相等时跳出循环不做写入。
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

    asm volatile("// atomic64_cmpxchg\n"
                 "1:	ldaxr	%1, %2\n"
                 "	cmp	%1, %3\n"
                 "	b.ne	2f\n"
                 "	stlxr	%w0, %4, %2\n"
                 "	cbnz	%w0, 1b\n"
                 "2:"
                 : "=&r"(res), "=&r"(previous), "+Q"(atom->counter)
                 : "Ir"(oldval), "r"(newval)
                 : "cc", "memory");

    return previous;
}
