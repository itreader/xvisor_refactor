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
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief Architecture specific 64bits synchronization mechanisms.
 */

#include <arch_atomic64.h>
#include <arch_barrier.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_types.h>

#ifdef CONFIG_SMP
#define LOCK_PREFIX "\n\tlock;\n"
#else
#define LOCK_PREFIX ""
#endif

/**
 * @brief 原子读取 64 位原子变量的值
 *
 * @param atom 指向 64 位原子变量的指针
 * @return 读取到的计数值
 *
 * @details 直接取出 counter 字段后执行 arch_rmb() 读屏障，保证该值
 *          不会被后续访问的乱序读取所覆盖。
 */
uint64_t __lock arch_atomic64_read(atomic64_t *atom)
{
    uint64_t ret;
    ret = atom->counter;
    arch_rmb();
    return ret;
}

/**
 * @brief 原子写入 64 位原子变量
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要写入的值
 *
 * @details 写入 counter 字段后执行 arch_wmb() 写屏障，保证该写入先于
 *          其后的内存访问对其他 CPU 可见。
 */
void __lock arch_atomic64_write(atomic64_t *atom, uint64_t value)
{
    atom->counter = value;
    arch_wmb();
}

/**
 * @brief 原子地将指定值加到 64 位原子变量上
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要累加的值
 *
 * @details 使用 LOCK 前缀的 addq 指令以 64 位宽度完成读改写
 *          （CONFIG_SMP 未开启时前缀为空），结果不返回。
 */
void __lock arch_atomic64_add(atomic64_t *atom, uint64_t value)
{
    asm volatile(LOCK_PREFIX " addq %1,%0\n\t" : "+m"(atom->counter) : "ir"(value));
}

/**
 * @brief 原子地从 64 位原子变量中减去指定值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要减去的值
 *
 * @details 使用 LOCK 前缀的 subq 指令以 64 位宽度完成读改写，结果不返回。
 */
void __lock arch_atomic64_sub(atomic64_t *atom, uint64_t value)
{
    asm volatile(LOCK_PREFIX " subq %1,%0\n\t" : "+m"(atom->counter) : "ir"(value));
}

/**
 * @brief 原子累加并返回 64 位原子变量累加后的新值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要累加的值
 * @return 累加后的新值（旧值与 value 之和）
 *
 * @details 使用 LOCK 前缀的 xaddq 指令：寄存器装入 value，执行后回填
 *          内存中的旧值，内存得到新值；返回值由旧值 oval 再加 value
 *          得到。
 */
uint64_t __lock arch_atomic64_add_return(atomic64_t *atom, uint64_t value)
{
    long oval;
    asm volatile(LOCK_PREFIX " xaddq %0,%1\n\t" : "=r"(oval), "+m"(atom->counter) : "0"(value) : "cc");

    return value + oval;
}

/**
 * @brief 原子减法并返回 64 位原子变量减法后的新值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param value 要减去的值
 * @return 减法后的新值
 *
 * @details 以 value 的无符号取反值复用 arch_atomic64_add_return()，
 *          借助模 2^64 回绕等价于减法。
 */
uint64_t __lock arch_atomic64_sub_return(atomic64_t *atom, uint64_t value)
{
    return arch_atomic64_add_return(atom, -value);
}

/**
 * @brief 原子交换 64 位原子变量的值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param newval 要写入的新值
 * @return 交换前原子变量中的旧值
 *
 * @details 使用 LOCK 前缀的 xchgq 指令，并声明 memory 与 cc 破坏，阻止
 *          编译器跨越交换点重排访问。
 */
uint64_t __lock arch_atomic64_xchg(atomic64_t *atom, uint64_t newval)
{
    uint64_t ret = newval;
    asm volatile(LOCK_PREFIX "xchgq %0, %1\n\t" : "+r"(ret), "+m"(atom->counter) : : "memory", "cc");
    return ret;
}

/**
 * @brief 原子比较并交换 64 位原子变量的值
 *
 * @param atom 指向 64 位原子变量的指针
 * @param oldval 期望的旧值
 * @param newval 比较成功时写入的新值
 * @return 比较前原子变量中的实际值；与 oldval 相等即表示交换成功
 *
 * @details 通过约束 "0"(oldval) 把期望值放入累加器，使用 LOCK 前缀的
 *          cmpxchgq 指令完成 64 位比较交换，比较结果反映在标志位上。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









uint64_t __lock arch_atomic64_cmpxchg(atomic64_t *atom, uint64_t oldval, uint64_t newval)
{
    long ret;
    asm volatile(LOCK_PREFIX "cmpxchgq %2,%1\n\t" : "=a"(ret), "+m"(atom->counter) : "r"(newval), "0"(oldval) : "memory");
    return ret;
}
