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
 * @file vmm_macros.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief VMM 常用预处理宏
 *
 * @details 提供类型检查的 min/max/clamp、对齐与按 2 的幂取整、容器结构
 *          转换、字节复制等通用宏；部分宏依赖 GCC 语句表达式扩展。
 */

#ifndef __VMM_MACROS_H__
#define __VMM_MACROS_H__

#include <vmm_compiler.h>

/**
 * @brief 计算成员在结构体中的字节偏移
 *
 * @param TYPE 结构体类型
 * @param MEMBER 成员名称
 * @return 成员相对于结构体起始地址的字节偏移
 */
#undef offsetof
#ifdef __compiler_offsetof
#define offsetof(TYPE, MEMBER) __compiler_offsetof(TYPE, MEMBER)
#else
#define offsetof(TYPE, MEMBER) ((size_t) & ((TYPE *)0)->MEMBER)
#endif

/**
 * @brief 求绝对值，结果为 signed long
 *
 * @param x 待求绝对值的值（char/short/int/long，可有符号或无符号）
 * @return x 的绝对值
 *
 * 根据 sizeof(x) 是否等于 sizeof(long) 选择 long 或 int 临时变量，
 * 返回值类型固定为 signed long。64 位类型请使用 abs64()；对大于
 * LONG_MAX 的无符号值，结果受 long 的表示范围限制。
 */
#define abs(x)                                                                                                                                       \
    ({                                                                                                                                               \
        long ret;                                                                                                                                    \
        if (sizeof(x) == sizeof(long)) {                                                                                                             \
            long __x = (x);                                                                                                                          \
            ret      = (__x < 0) ? -__x : __x;                                                                                                       \
        } else {                                                                                                                                     \
            int __x = (x);                                                                                                                           \
            ret     = (__x < 0) ? -__x : __x;                                                                                                        \
        }                                                                                                                                            \
        ret;                                                                                                                                         \
    })

/**
 * @brief 求 64 位有符号整数的绝对值
 *
 * @param x 待求绝对值的值
 * @return x 的绝对值，类型为 int64_t
 */
#define abs64(x)                                                                                                                                     \
    ({                                                                                                                                               \
        int64_t __x = (x);                                                                                                                           \
        (__x < 0) ? -__x : __x;                                                                                                                      \
    })

/*
 * min()/max()/clamp() 系列宏在比较前进行严格的类型检查，实现方式是对
 * 两个临时变量的地址做一次“看似无用”的比较；若类型不一致，编译器会
 * 产生指针类型不匹配的告警。
 */

/**
 * @brief 求两个值中的较小值，要求两者类型一致
 *
 * @param x 值1
 * @param y 值2
 * @return 较小值
 */
#define min(x, y)                                                                                                                                    \
    ({                                                                                                                                               \
        typeof(x) _min1 = (x);                                                                                                                       \
        typeof(y) _min2 = (y);                                                                                                                       \
        (void)(&_min1 == &_min2);                                                                                                                    \
        _min1 < _min2 ? _min1 : _min2;                                                                                                               \
    })

/**
 * @brief 求两个值中的较大值，要求两者类型一致
 *
 * @param x 值1
 * @param y 值2
 * @return 较大值
 */
#define max(x, y)                                                                                                                                    \
    ({                                                                                                                                               \
        typeof(x) _max1 = (x);                                                                                                                       \
        typeof(y) _max2 = (y);                                                                                                                       \
        (void)(&_max1 == &_max2);                                                                                                                    \
        _max1 > _max2 ? _max1 : _max2;                                                                                                               \
    })

/**
 * @brief 求三个值中的最小值，要求三者类型一致
 *
 * @param x 值1
 * @param y 值2
 * @param z 值3
 * @return 最小值
 */
#define min3(x, y, z)                                                                                                                                \
    ({                                                                                                                                               \
        typeof(x) _min1 = (x);                                                                                                                       \
        typeof(y) _min2 = (y);                                                                                                                       \
        typeof(z) _min3 = (z);                                                                                                                       \
        (void)(&_min1 == &_min2);                                                                                                                    \
        (void)(&_min1 == &_min3);                                                                                                                    \
        _min1 < _min2 ? (_min1 < _min3 ? _min1 : _min3) : (_min2 < _min3 ? _min2 : _min3);                                                           \
    })

/**
 * @brief 求三个值中的最大值，要求三者类型一致
 *
 * @param x 值1
 * @param y 值2
 * @param z 值3
 * @return 最大值
 */
#define max3(x, y, z)                                                                                                                                \
    ({                                                                                                                                               \
        typeof(x) _max1 = (x);                                                                                                                       \
        typeof(y) _max2 = (y);                                                                                                                       \
        typeof(z) _max3 = (z);                                                                                                                       \
        (void)(&_max1 == &_max2);                                                                                                                    \
        (void)(&_max1 == &_max3);                                                                                                                    \
        _max1 > _max2 ? (_max1 > _max3 ? _max1 : _max3) : (_max2 > _max3 ? _max2 : _max3);                                                           \
    })

/**
 * @brief 返回两个值中非零的那个，两者都非零时返回较小值
 *
 * @param x 值1
 * @param y 值2
 * @return 两者都非零时返回较小值；仅一个为零时返回另一个；两者均为零时返回 0
 */
#define min_not_zero(x, y)                                                                                                                           \
    ({                                                                                                                                               \
        typeof(x) __x = (x);                                                                                                                         \
        typeof(y) __y = (y);                                                                                                                         \
        __x == 0 ? __y : ((__y == 0) ? __x : min(__x, __y));                                                                                         \
    })

/**
 * @brief 将值限制到指定区间，并进行严格类型检查
 *
 * @param val 当前值
 * @param min 允许的最小值
 * @param max 允许的最大值
 * @return 限制在 [min, max] 区间内的值
 *
 * 该宏对 min/max 做严格类型检查，确保它们与 val 类型一致（参见其中看似
 * 无用的指针比较）。
 */
#define clamp(val, min, max)                                                                                                                         \
    ({                                                                                                                                               \
        typeof(val) __val = (val);                                                                                                                   \
        typeof(min) __min = (min);                                                                                                                   \
        typeof(max) __max = (max);                                                                                                                   \
        (void)(&__val == &__min);                                                                                                                    \
        (void)(&__val == &__max);                                                                                                                    \
        __val = __val < __min ? __min : __val;                                                                                                       \
        __val > __max ? __max : __val;                                                                                                               \
    })

/*
 * 如果不能接受严格类型检查，可以显式指定比较所用的类型。
 * 当然也可以完全不使用 min/max/clamp。
 */

/**
 * @brief 使用指定类型求两个值中的较小值
 *
 * @param type 临时变量与比较使用的类型
 * @param x 值1
 * @param y 值2
 * @return 较小值
 */
#define min_t(type, x, y)                                                                                                                            \
    ({                                                                                                                                               \
        type __min1 = (x);                                                                                                                           \
        type __min2 = (y);                                                                                                                           \
        __min1 < __min2 ? __min1 : __min2;                                                                                                           \
    })

/**
 * @brief 使用指定类型求两个值中的较大值
 *
 * @param type 临时变量与比较使用的类型
 * @param x 值1
 * @param y 值2
 * @return 较大值
 */
#define max_t(type, x, y)                                                                                                                            \
    ({                                                                                                                                               \
        type __max1 = (x);                                                                                                                           \
        type __max2 = (y);                                                                                                                           \
        __max1 > __max2 ? __max1 : __max2;                                                                                                           \
    })

/**
 * @brief 使用指定类型将值限制到指定区间
 *
 * @param type 临时变量使用的类型
 * @param val 当前值
 * @param min 允许的最小值
 * @param max 允许的最大值
 * @return 限制在 [min, max] 区间内的值
 *
 * 该宏不做类型检查，所有比较均使用 type 类型的临时变量完成。
 */
#define clamp_t(type, val, min, max)                                                                                                                 \
    ({                                                                                                                                               \
        type __val = (val);                                                                                                                          \
        type __min = (min);                                                                                                                          \
        type __max = (max);                                                                                                                          \
        __val      = __val < __min ? __min : __val;                                                                                                  \
        __val > __max ? __max : __val;                                                                                                          \
    })

/**
 * @brief 使用 val 的类型将值限制到指定区间
 *
 * @param val 当前值
 * @param min 允许的最小值
 * @param max 允许的最大值
 * @return 限制在 [min, max] 区间内的值
 *
 * 该宏不做类型检查，临时变量类型取自参数 val。当 val 为无符号类型，
 * 而 min/max 以无后缀字面量给出（默认推断为有符号整型）时尤其有用。
 */
#define clamp_val(val, min, max)                                                                                                                     \
    ({                                                                                                                                               \
        typeof(val) __val = (val);                                                                                                                   \
        typeof(val) __min = (min);                                                                                                                   \
        typeof(val) __max = (max);                                                                                                                   \
        __val             = __val < __min ? __min : __val;                                                                                           \
        __val > __max ? __max : __val;                                                                                                   \
    })

/**
 * @brief 交换两个变量的值
 *
 * @param a 变量 a
 * @param b 变量 b
 *
 * 两个变量必须类型一致；宏通过一个临时变量完成交换。
 */
#define swap(a, b)                                                                                                                                   \
    do {                                                                                                                                             \
        typeof(a) __tmp = (a);                                                                                                                       \
        (a)             = (b);                                                                                                                       \
        (b)             = __tmp;                                                                                                                     \
    } while (0)

/** @name 对齐辅助宏
 *
 * 对齐粒度 a 必须为 2 的幂，否则基于掩码的实现不成立。
 *  @{ */
#define __align_vmm(x, a)         __align_vmm_mask(x, (typeof(x))(a) - 1) /**< 把 x 向上对齐到 a 的整数倍 */
#define __align_vmm_mask(x, mask) (((x) + (mask)) & ~(mask))              /**< 用掩码 mask 把 x 向上对齐 */
#define align(x, a)               __align_vmm((x), (a))                   /**< 把 x 向上对齐到 a 的整数倍 */
#define __align_mask(x, mask)     __align_vmm_mask((x), (mask))           /**< 用掩码 mask 把 x 向上对齐 */
#define ptr_align(p, a)           ((typeof(p))align((uint64_t)(p), (a)))  /**< 把指针 p 向上对齐到 a 字节，返回原指针类型 */
#define is_aligned(x, a)          (((x) & ((typeof(x))(a) - 1)) == 0)     /**< 判断 x 是否按 a 字节对齐 */
/** @} */

/**
 * @brief 将字节值复制到机器字的每个字节
 *
 * @param x 待复制的字节值，应只使用低 8 位（0~0xFF）
 * @return 每个字节均为 x 低 8 位的机器字
 */
#define repeat_byte(x)            ((~0ul / 0xff) * (x))

/**
 * @brief 由结构体成员的指针得到宿主结构体的指针
 *
 * @param ptr 成员指针
 * @param type 成员所嵌入的宿主结构体类型
 * @param member 成员在结构体中的名称
 * @return 宿主结构体指针
 */
#define container_of(ptr, type, member)                                                                                                              \
    ({                                                                                                                                               \
        const typeof(((type *)0)->member) *__mptr = (ptr);                                                                                           \
        (type *)((char *)__mptr - offsetof(type, member));                                                                                           \
    })

/**
 * @brief 计算数组元素个数
 *
 * @param x 数组对象（不能是指针）
 * @return 数组元素个数
 */
#define array_size(x)                 (sizeof(x) / sizeof((x)[0]))

/**
 * @brief 计算结构体成员的大小
 *
 * @param t 结构体类型
 * @param f 成员名称
 * @return 该成员所占的字节数
 */
#define field_sizeof(t, f)            (sizeof(((t *)0)->f))

/*
 * 下面的实现看起来比必要的更复杂：round_down 中取反的掩码必须与结果
 * 具有相同的宽度，同时每个宏参数只能求值一次。
 */
#define __round_mask(x, y)            ((__typeof__(x))((y) - 1)) /**< 生成 (y-1) 的 x 类型掩码（y 为 2 的幂时即低 log2(y) 位全 1） */

/**
 * @brief 将 x 向上取整为 y 的整数倍
 *
 * @param x 待取整的值
 * @param y 取整粒度，必须为 2 的幂
 * @return 不小于 x 且为 y 整数倍的最小值
 */
#define round_up(x, y)                ((((x) - 1) | __round_mask(x, y)) + 1)
/**
 * @brief 将 x 向下取整为 y 的整数倍
 *
 * @param x 待取整的值
 * @param y 取整粒度，必须为 2 的幂
 * @return 不大于 x 且为 y 整数倍的最大值
 */
#define round_down(x, y)              ((x) & ~__round_mask(x, y))

/**
 * @brief 返回 2^order 个单元组成的一块的大小
 *
 * @param order 以 2 为底的指数
 * @return 2^order
 */
#define order_size(order)             (0x01UL << (order))

/**
 * @brief 返回 2^order 大小块的偏移掩码
 *
 * @param order 以 2 为底的指数
 * @return 低 order 位全 1 的掩码
 */
#define order_mask(order)             (order_size(order) - 1)

/**
 * @brief 将 x 向下对齐到 2^order 的整数倍
 *
 * @param x 待对齐的地址或数值
 * @param order 以 2 为底的对齐指数
 * @return 向下对齐后的值
 */
#define order_align(x, order)         ((x) & ~order_mask(order))

/**
 * @brief 将大小 x 向上取整为 2^order 的整数倍
 *
 * @param x 待取整的大小
 * @param order 以 2 为底的取整指数
 * @return 向上取整后的大小
 */
#define roundup2_order_size(x, order) (((x) & order_mask(order)) ? order_align(x, order) + order_size(order) : (x))

/**
 * @brief 计算覆盖大小 x 所需的 2^order 大小块的数量
 *
 * @param x 待覆盖的大小
 * @param order 以 2 为底的块大小指数
 * @return 所需块数（x 为 0 时返回 0）
 */
#define size_to_order(x, order)       (((x) >> (order)) + (((x) & order_mask(order)) ? 1 : 0))

#endif /* __VMM_MACROS_H__ */
