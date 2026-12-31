/**
 * Copyright (c) 2012 Anup Patel.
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
 * @author Pranav Sawargaonkar (pranav.sawargaonkar@gmail.com)
 * @author Jean-Christophe Dubois <jcd@tribudubois.net>
 * @brief ARM specific synchronization mechanisms.
 */

#include <arch_atomic.h>
#include <arch_barrier.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_types.h>

/**
 * @brief 原子读取 32 位原子变量的值
 *
 * @param atom 指向原子变量的指针
 * @return 读取到的值
 *
 * @details 先普通取值再执行 arch_rmb()，保证后续访问不会被重排到读取之前。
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
 *
 * @details 写入后执行 arch_wmb()，保证该写入先于其后的访问对其他 CPU 可见。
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
 * @details 使用 ldrex/strex 独占访问指令构成重试循环：strex 返回非零
 *          （独占被打破）时从头重试，返回值不对外提供。
 */
void __lock arch_atomic_add(atomic_t *atom, long value)
{
    uint32_t tmp;
    long     result;

    __asm__ __volatile__("@ atomic_add\n"
                         "1:     ldrex   %0, [%3]\n" /* Load atom->counter(%3) to result (%0) */
                         "	add     %0, %0, %4\n"    /* Add value (%4) to result */
                         "	strex   %1, %0, [%3]\n"  /* Save result (%0) to atom->counter (%3)
                                                      * Result of this operation will be in tmp (%1)
                                                      * if store operation success tmp is 0 or else 1
                                                      */
                         "	teq     %1, #0\n"        /* Compare tmp (%1) result with 0 */
                         "	bne     1b"              /* If fails go back to 1 and retry else return */
                         : "=&r"(result), "=&r"(tmp), "+Qo"(atom->counter)
                         : "r"(&atom->counter), "Ir"(value)
                         : "cc");
}

/**
 * @brief 原子地从原子变量中减去指定值
 *
 * @param atom 指向原子变量的指针
 * @param value 要减去的值
 *
 * @details 与 arch_atomic_add() 相同，只是把加法换成减法，返回值不对外提供。
 */
void __lock arch_atomic_sub(atomic_t *atom, long value)
{
    uint32_t tmp;
    long     result;

    __asm__ __volatile__("@ atomic_sub\n"
                         "1:     ldrex   %0, [%3]\n" /* Load atom->counter(%3) to result (%0) */
                         "	sub     %0, %0, %4\n"    /* Substract value (%4) to result (%0) */
                         "	strex   %1, %0, [%3]\n"  /* Save result (%0) to atom->counter (%3)
                                                      * Result of this operation will be in tmp (%1)
                                                      * if store operation success tmp (%1) is 0
                                                      */
                         "	teq     %1, #0\n"        /* Compare tmp (%1) result with 0 */
                         "	bne     1b"              /* If fails go back to 1 and retry else return */
                         : "=&r"(result), "=&r"(tmp), "+Qo"(atom->counter)
                         : "r"(&atom->counter), "Ir"(value)
                         : "cc");
}

/**
 * @brief 原子累加并返回累加后的新值
 *
 * @param atom 指向原子变量的指针
 * @param value 要累加的值
 * @return 累加后的新值
 *
 * @details 由 ldrex/strex 重试循环算出新值，循环退出时 result 即为写入原子变量的值。
 */
long __lock arch_atomic_add_return(atomic_t *atom, long value)
{
    uint32_t tmp;
    long     result;

    __asm__ __volatile__("@ atomic_add_return\n"
                         "1:     ldrex   %0, [%3]\n" /* Load atom->counter(%3) to result (%0) */
                         "	add     %0, %0, %4\n"    /* Add value (%4) to result */
                         "	strex   %1, %0, [%3]\n"  /* Save result (%0) to atom->counter (%3)
                                                      * Result of this operation will be in tmp (%1)
                                                      * if store operation success tmp is 0 or else 1
                                                      */
                         "	teq     %1, #0\n"        /* Compare tmp (%1) result with 0 */
                         "	bne     1b"              /* If fails go back to 1 and retry else return */
                         : "=&r"(result), "=&r"(tmp), "+Qo"(atom->counter)
                         : "r"(&atom->counter), "Ir"(value)
                         : "cc");

    return result;
}

/**
 * @brief 原子减法并返回减法后的新值
 *
 * @param atom 指向原子变量的指针
 * @param value 要减去的值
 * @return 减法后的新值
 *
 * @details 由 ldrex/strex 重试循环算出新值，循环退出时 result 即为写入原子变量的值。
 */
long __lock arch_atomic_sub_return(atomic_t *atom, long value)
{
    uint32_t tmp;
    long     result;

    __asm__ __volatile__("@ atomic_sub_return\n"
                         "1:     ldrex   %0, [%3]\n" /* Load atom->counter(%3) to result (%0) */
                         "	sub     %0, %0, %4\n"    /* Substract value (%4) to result (%0) */
                         "	strex   %1, %0, [%3]\n"  /* Save result (%0) to atom->counter (%3)
                                                      * Result of this operation will be in tmp (%1)
                                                      * if store operation success tmp is 0 or else 1
                                                      */
                         "	teq     %1, #0\n"        /* Compare tmp (%1) result with 0 */
                         "	bne     1b"              /* If fails go back to 1 and retry else return */
                         : "=&r"(result), "=&r"(tmp), "+Qo"(atom->counter)
                         : "r"(&atom->counter), "Ir"(value)
                         : "cc");

    return result;
}

/**
 * @brief 原子交换原子变量的值
 *
 * @param atom 指向原子变量的指针
 * @param newval 要写入的新值
 * @return 交换前的旧值
 *
 * @details 外层 do-while 依据 strex 的状态位重试，直到独占存储成功为止。
 */
long __lock arch_atomic_xchg(atomic_t *atom, long newval)
{
    long previous, res;

    do {
        __asm__ __volatile__("@ atomic_xchg\n"
                             "ldrex	%1, [%3]\n"
                             "mov	%0, #0\n"
                             "strex %0, %4, [%3]\n"
                             : "=&r"(res), "=&r"(previous), "+Qo"(atom->counter)
                             : "r"(&atom->counter), "r"(newval)
                             : "cc");
    } while (res);

    return previous;
}

/**
 * @brief 原子比较并交换原子变量的值
 *
 * @param atom 指向原子变量的指针
 * @param oldval 期望的旧值
 * @param newval 比较成功时写入的新值
 * @return 操作前原子变量的实际值：等于 oldval 表示交换已发生，否则未做修改
 *
 * @details 用 ldrex 取值后 teq 比较 oldval，仅相等时才由 strexeq 写入 newval；
 *          不相等时 strex 不执行、状态位保持为 0，因此循环随即结束。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
long __lock arch_atomic_cmpxchg(atomic_t *atom, long oldval, long newval)
{
    long previous, res;

    do {
        __asm__ __volatile__("@ atomic_cmpxchg\n"
                             "ldrex	%1, [%3]\n"
                             "mov	%0, #0\n"
                             "teq	%1, %4\n"
                             "strexeq %0, %5, [%3]\n"
                             : "=&r"(res), "=&r"(previous), "+Qo"(atom->counter)
                             : "r"(&atom->counter), "Ir"(oldval), "r"(newval)
                             : "cc");
    } while (res);

    return previous;
}
