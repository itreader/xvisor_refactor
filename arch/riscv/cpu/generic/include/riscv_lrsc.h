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
 * @file riscv_lrsc.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 基于 LR/SC 的原子操作宏
 *
 * @details 使用加载保留（LR）与条件存储（SC）指令对实现原子交换与
 *          比较交换；SC 失败时在循环中重试，并在成功后执行
 *          "fence rw, rw" 内存屏障。
 */
#ifndef __RISCV_LRSC_H__
#define __RISCV_LRSC_H__

#ifndef __ASSEMBLY__

/**
 * @brief 按指定宽度执行原子交换的内部实现
 *
 * @param ptr 目标内存地址
 * @param new 要写入的新值
 * @param size 操作宽度（4 或 8 字节）
 * @return 交换前内存中的旧值
 *
 * @details 通过 LR/SC 循环完成交换，4 字节使用 lr.w/sc.w，8 字节使用
 *          lr.d/sc.d；其他宽度不执行任何操作。
 */
#define __xchg(ptr, new, size)                                                                                                                       \
    ({                                                                                                                                               \
        __typeof__(ptr)    __ptr = (ptr);                                                                                                            \
        __typeof__(*(ptr)) __new = (new);                                                                                                            \
        __typeof__(*(ptr)) __ret;                                                                                                                    \
        register uint32_t  __rc;                                                                                                                     \
        switch (size) {                                                                                                                              \
            case 4:                                                                                                                                  \
                __asm__ __volatile__("0:	lr.w %0, %2\n"                                                                                              \
                                     "	sc.w.rl %1, %z3, %2\n"                                                                                        \
                                     "	bnez %1, 0b\n"                                                                                                \
                                     "	fence rw, rw\n"                                                                                               \
                                     : "=&r"(__ret), "=&r"(__rc), "+A"(*__ptr)                                                                       \
                                     : "rJ"(__new)                                                                                                   \
                                     : "memory");                                                                                                    \
                break;                                                                                                                               \
            case 8:                                                                                                                                  \
                __asm__ __volatile__("0:	lr.d %0, %2\n"                                                                                              \
                                     "	sc.d.rl %1, %z3, %2\n"                                                                                        \
                                     "	bnez %1, 0b\n"                                                                                                \
                                     "	fence rw, rw\n"                                                                                               \
                                     : "=&r"(__ret), "=&r"(__rc), "+A"(*__ptr)                                                                       \
                                     : "rJ"(__new)                                                                                                   \
                                     : "memory");                                                                                                    \
                break;                                                                                                                               \
            default:                                                                                                                                 \
                break;                                                                                                                               \
        }                                                                                                                                            \
        __ret;                                                                                                                                       \
    })

/**
 * @brief 原子交换指针指向的值
 *
 * @param ptr 目标内存地址
 * @param n 要写入的新值
 * @return 交换前内存中的旧值
 */
#define xchg(ptr, n)                                                                                                                                 \
    ({                                                                                                                                               \
        __typeof__(*(ptr)) _n_ = (n);                                                                                                                \
        (__typeof__(*(ptr)))__xchg((ptr), _n_, sizeof(*(ptr)));                                                                                      \
    })

/**
 * @brief 按指定宽度执行原子比较交换的内部实现
 *
 * @param ptr 目标内存地址
 * @param old 期望的旧值
 * @param new 匹配时写入的新值
 * @param size 操作宽度（4 或 8 字节）
 * @return 内存中原有的值；与 old 不相等时不做写入
 *
 * @details 使用 LR/SC 循环实现：先比较 lr 读出的值与 old，相等才执行
 *          sc，sc 失败则重新尝试；其他宽度不执行任何操作。
 */
#define __cmpxchg(ptr, old, new, size)                                                                                                               \
    ({                                                                                                                                               \
        __typeof__(ptr)    __ptr = (ptr);                                                                                                            \
        __typeof__(*(ptr)) __old = (old);                                                                                                            \
        __typeof__(*(ptr)) __new = (new);                                                                                                            \
        __typeof__(*(ptr)) __ret;                                                                                                                    \
        register uint32_t  __rc;                                                                                                                     \
        switch (size) {                                                                                                                              \
            case 4:                                                                                                                                  \
                __asm__ __volatile__("0:	lr.w %0, %2\n"                                                                                              \
                                     "	bne  %0, %z3, 1f\n"                                                                                           \
                                     "	sc.w.rl %1, %z4, %2\n"                                                                                        \
                                     "	bnez %1, 0b\n"                                                                                                \
                                     "	fence rw, rw\n"                                                                                               \
                                     "1:\n"                                                                                                          \
                                     : "=&r"(__ret), "=&r"(__rc), "+A"(*__ptr)                                                                       \
                                     : "rJ"(__old), "rJ"(__new)                                                                                      \
                                     : "memory");                                                                                                    \
                break;                                                                                                                               \
            case 8:                                                                                                                                  \
                __asm__ __volatile__("0:	lr.d %0, %2\n"                                                                                              \
                                     "	bne %0, %z3, 1f\n"                                                                                            \
                                     "	sc.d.rl %1, %z4, %2\n"                                                                                        \
                                     "	bnez %1, 0b\n"                                                                                                \
                                     "	fence rw, rw\n"                                                                                               \
                                     "1:\n"                                                                                                          \
                                     : "=&r"(__ret), "=&r"(__rc), "+A"(*__ptr)                                                                       \
                                     : "rJ"(__old), "rJ"(__new)                                                                                      \
                                     : "memory");                                                                                                    \
                break;                                                                                                                               \
            default:                                                                                                                                 \
                break;                                                                                                                               \
        }                                                                                                                                            \
        __ret;                                                                                                                                       \
    })

/**
 * @brief 原子比较并交换指针指向的值
 *
 * @param ptr 目标内存地址
 * @param o 期望的旧值
 * @param n 匹配时写入的新值
 * @return 内存中原有的值；与 o 不相等时不做写入
 */
#define cmpxchg(ptr, o, n)                                                                                                                           \
    ({                                                                                                                                               \
        __typeof__(*(ptr)) _o_ = (o);                                                                                                                \
        __typeof__(*(ptr)) _n_ = (n);                                                                                                                \
        (__typeof__(*(ptr)))__cmpxchg((ptr), _o_, _n_, sizeof(*(ptr)));                                                                              \
    })

/**
 * @brief 清除当前 HART 的保留集（放弃未完成的 LR 预留）
 *
 * @details 通过一条必然失败的 sc 指令清空保留集，用于避免残留的预留
 *          状态影响后续的 SC 指令；宽度由 volatile 临时变量的类型决定。
 */
#define clrx()                                                                                                                                       \
    ({                                                                                                                                               \
        volatile uint64_t __tmp = 0;                                                                                                                 \
        switch (sizeof(__tmp)) {                                                                                                                     \
            case 4:                                                                                                                                  \
                __asm__ __volatile__("	sc.w zero, zero, %0\n" : "+A"(__tmp) : : "memory");                                                          \
                break;                                                                                                                               \
            case 8:                                                                                                                                  \
                __asm__ __volatile__("	sc.d zero, zero, %0\n" : "+A"(__tmp) : : "memory");                                                          \
                break;                                                                                                                               \
            default:                                                                                                                                 \
                break;                                                                                                                               \
        }                                                                                                                                            \
    })

#endif /* __ASSEMBLY__ */

#endif
