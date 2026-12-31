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
 * @file cpu_atomic.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief ARM64 specific synchronization mechanisms.
 */

#include <arch_atomic.h>
#include <arch_barrier.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_types.h>

/**
 * @brief 原子读取原子变量的值
 *
 * @param atom 指向原子变量的指针
 * @return 读取到的值
 *
 * @details 按 counter 的完整宽度（AArch64 下为 long）直接读取，随后执行
 *          arch_rmb() 读内存屏障，保证依赖该值的访存不被重排到读取之前。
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
 * @details 按 counter 的完整宽度直接写入，随后执行 arch_wmb() 写内存屏障，
 *          保证该写入先于后续访存对其他处理器可见。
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
 * @details 以 ldxr/stxr 独占读出—写回循环完成累加，独占写回失败
 *          （stxr 返回非零）时重试；运算以 32 位（W 寄存器）访问
 *          counter，结果不返回。
 */
void __lock arch_atomic_add(atomic_t *atom, long value)
{
    uint32_t tmp;
    long     result;

    asm volatile("// atomic_add\n"
                 "1:	ldxr	%w0, [%3]\n"
                 "	add	%w0, %w0, %w4\n"
                 "	stxr	%w1, %w0, [%3]\n"
                 "	cbnz	%w1,1b"
                 : "=&r"(result), "=&r"(tmp), "+o"(atom->counter)
                 : "r"(&atom->counter), "Ir"(value)
                 : "cc");
}

/**
 * @brief 原子地从原子变量中减去指定值
 *
 * @param atom 指向原子变量的指针
 * @param value 要减去的值
 *
 * @details 以 ldxr/stxr 独占读出—写回循环完成相减，独占写回失败时重试；
 *          运算以 32 位（W 寄存器）访问 counter，结果不返回。
 */
void __lock arch_atomic_sub(atomic_t *atom, long value)
{
    uint32_t tmp;
    long     result;

    asm volatile("// atomic_sub\n"
                 "1:	ldxr	%w0, [%3]\n"
                 "	sub	%w0, %w0, %w4\n"
                 "	stxr	%w1, %w0, [%3]\n"
                 "	cbnz	%w1, 1b"
                 : "=&r"(result), "=&r"(tmp), "+o"(atom->counter)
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
 * @details 使用 ldaxr/stlxr 带 acquire/release 语义的独占读改循环（以 32 位
 *          W 寄存器访问 counter），stlxr 写回失败时重试，返回写入内存后的
 *          新值。
 */
long __lock arch_atomic_add_return(atomic_t *atom, long value)
{
    uint32_t tmp;
    long     result;

    asm volatile("// atomic_add_return\n"
                 "1:	ldaxr	%w0, [%3]\n"
                 "	add	%w0, %w0, %w4\n"
                 "	stlxr	%w1, %w0, [%3]\n"
                 "	cbnz	%w1, 1b"
                 : "=&r"(result), "=&r"(tmp), "+o"(atom->counter)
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
 * @details 使用 ldaxr/stlxr 带 acquire/release 语义的独占读改循环（以 32 位
 *          W 寄存器访问 counter），stlxr 写回失败时重试，返回写入内存后的
 *          新值。
 */
long __lock arch_atomic_sub_return(atomic_t *atom, long value)
{
    uint32_t tmp;
    long     result;

    asm volatile("// atomic_sub_return\n"
                 "1:	ldaxr	%w0, [%3]\n"
                 "	sub	%w0, %w0, %w4\n"
                 "	stlxr	%w1, %w0, [%3]\n"
                 "	cbnz	%w1, 1b"
                 : "=&r"(result), "=&r"(tmp), "+o"(atom->counter)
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
 * @details 以 ldaxr 取出旧值、stlxr 写入 newval（均以 32 位 W 寄存器访问
 *          counter），独占写回失败时整轮重试，直至写入成功。
 */
long __lock arch_atomic_xchg(atomic_t *atom, long newval)
{
    uint32_t tmp;
    long     previous;

    asm volatile("// atomic_xchg\n"
                 "1:	ldaxr	%w1, [%3]\n"
                 "	stlxr	%w0, %w4, [%3]\n"
                 "	cbnz	%w0, 1b\n"
                 : "=&r"(tmp), "=&r"(previous), "+o"(atom->counter)
                 : "r"(&atom->counter), "Ir"(newval)
                 : "cc");

    return previous;
}

/**
 * @brief 原子比较并交换原子变量的值
 *
 * @param atom 指向原子变量的指针
 * @param oldval 期望的旧值
 * @param newval 比较成功时写入的新值
 * @return 操作前读到的当前值（比较失败时即为实际旧值）
 *
 * @details 以 ldaxr 读出当前值并与 oldval 比较（均以 32 位 W 寄存器访问
 *          counter）：相等时用 stlxr 写入 newval（写回失败则整轮重试），
 *          不相等时跳出循环不做写入。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









long __lock arch_atomic_cmpxchg(atomic_t *atom, long oldval, long newval)
{
    uint32_t tmp;
    long     previous;

    asm volatile("// atomic_cmpxchg\n"
                 "1:	ldaxr	%w1, [%3]\n"
                 "	cmp	%w1, %w4\n"
                 "	b.ne	2f\n"
                 "	stlxr	%w0, %w5, [%3]\n"
                 "	cbnz	%w0, 1b\n"
                 "2:"
                 : "=&r"(tmp), "=&r"(previous), "+o"(atom->counter)
                 : "r"(&atom->counter), "Ir"(oldval), "r"(newval)
                 : "cc");

    return previous;
}
