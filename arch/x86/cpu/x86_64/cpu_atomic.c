/**
 * Copyright (c) 2010 Himanshu Chauhan.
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
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief Architecture specific implementation of synchronization mechanisms.
 */

#include <arch_atomic.h>
#include <arch_barrier.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_types.h>

#if defined(CONFIG_SMP)
#define LOCK_PREFIX "lock;\n"
#else
#define LOCK_PREFIX ""
#endif

/**
 * @brief 原子读取原子变量的值
 *
 * @param atom 指向原子变量的指针
 * @return 读取到的计数值
 *
 * @details 直接取出 counter 字段后执行 arch_rmb() 读屏障，保证该值
 *          不会被后续访问的乱序读取所覆盖。
 */
long __lock arch_atomic_read(atomic_t *atom)
{
    long ret = atom->counter;
    arch_rmb();
    return ret;
}

/**
 * @brief 原子写入原子变量
 *
 * @param atom 指向原子变量的指针
 * @param value 要写入的值
 *
 * @details 写入 counter 字段后执行 arch_wmb() 写屏障，保证该写入先于
 *          其后的内存访问对其他 CPU 可见。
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
 *
 * @details 使用 LOCK 前缀的 addl 指令完成读改写（CONFIG_SMP 未开启时
 *          前缀为空），指令以 32 位宽度更新 counter。累加结果不返回，
 *          需要新值时应使用 arch_atomic_add_return()。
 */
void __lock arch_atomic_add(atomic_t *atom, long value)
{
    asm volatile(LOCK_PREFIX " addl %k1,%k0\n\t" : "+m"(atom->counter) : "ir"(value));
}

/**
 * @brief 原子地从原子变量中减去指定值
 *
 * @param atom 指向原子变量的指针
 * @param value 要减去的值
 *
 * @details 使用 LOCK 前缀的 subl 指令以 32 位宽度完成读改写，结果不返回。
 */
void __lock arch_atomic_sub(atomic_t *atom, long value)
{
    asm volatile(LOCK_PREFIX " subl %k1,%k0\n\t" : "+m"(atom->counter) : "ir"(value));
}

/**
 * @brief 原子累加并返回累加后的新值
 *
 * @param atom 指向原子变量的指针
 * @param value 要累加的值
 * @return 累加后的新值（旧值与 value 之和）
 *
 * @details 使用 LOCK 前缀的 xaddl 指令：寄存器装入 value，执行后回填
 *          内存中的旧值，内存得到新值；因此返回值由旧值 oval 再加
 *          value 得到。
 */
long __lock arch_atomic_add_return(atomic_t *atom, long value)
{
    long oval;
    asm volatile(LOCK_PREFIX " xaddl %k0,%k1\n\t" : "=r"(oval), "+m"(atom->counter) : "0"(value) : "cc");

    return value + oval;
}

/**
 * @brief 原子减法并返回减法后的新值
 *
 * @param atom 指向原子变量的指针
 * @param value 要减去的值
 * @return 减法后的新值
 *
 * @details 以负值复用 arch_atomic_add_return() 的原子加法实现。
 */
long __lock arch_atomic_sub_return(atomic_t *atom, long value)
{
    return arch_atomic_add_return(atom, -value);
}

/**
 * @brief 原子交换原子变量的值
 *
 * @param atom 指向原子变量的指针
 * @param newval 要写入的新值
 * @return 交换前原子变量中的旧值
 *
 * @details 使用 LOCK 前缀的 xchgl 指令，同时声明 memory 与 cc 破坏，
 *          阻止编译器跨越交换点重排访问。
 */
long __lock arch_atomic_xchg(atomic_t *atom, long newval)
{
    long ret = newval;
    asm volatile(LOCK_PREFIX "xchgl %k0, %k1\n\t" : "+r"(ret), "+m"(atom->counter) : : "memory", "cc");
    return ret;
}

/**
 * @brief 原子比较并交换原子变量的值
 *
 * @param atom 指向原子变量的指针
 * @param oldval 期望的旧值
 * @param newval 比较成功时写入的新值
 * @return 比较前原子变量中的实际值；与 oldval 相等即表示交换成功
 *
 * @details 通过约束 "0"(oldval) 把期望值放入累加器，使用 LOCK 前缀的
 *          cmpxchgl 指令完成比较交换，比较结果反映在标志位上。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









long __lock arch_atomic_cmpxchg(atomic_t *atom, long oldval, long newval)
{
    long ret;
    asm volatile(LOCK_PREFIX "cmpxchgl %k2,%k1\n\t" : "=a"(ret), "+m"(atom->counter) : "r"(newval), "0"(oldval) : "memory");
    return ret;
}
