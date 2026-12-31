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
 * @file mathlib.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 常用数学运算库
 */

#ifndef __MATHLIB_H__
#define __MATHLIB_H__

#include <arch_config.h>
#include <vmm_types.h>

#if !defined(ARCH_HAS_DIVISON_OPERATION)

#define do_abs(x) ((x) < 0 ? -(x) : (x))

extern uint64_t do_udiv64(uint64_t dividend, uint64_t divisor, uint64_t *remainder);

/**
 * @brief 无符号 64 位除法
 *
 * @param[in] value   被除数
 * @param[in] divisor 除数
 *
 * @return value / divisor 的商，余数被丢弃
 *
 * @details 仅在未定义 ARCH_HAS_DIVISON_OPERATION 时以软件实现提供，
 *          内部转调 do_udiv64。divisor 为 0 时行为未定义。
 */

static inline uint64_t udiv64(uint64_t value, uint64_t divisor)
{
    uint64_t r;
    return do_udiv64(value, divisor, &r);
}

/**
 * @brief 无符号 64 位取模
 *
 * @param[in] value   被除数
 * @param[in] divisor 除数
 *
 * @return value % divisor 的余数
 *
 * @details 内部用 do_udiv64 求商并丢弃，只返回余数。divisor 为 0 时
 *          行为未定义。
 */

static inline uint64_t umod64(uint64_t value, uint64_t divisor)
{
    uint64_t r;
    do_udiv64(value, divisor, &r);
    return r;
}

/**
 * @brief 有符号 64 位除法
 *
 * @param[in] value   被除数
 * @param[in] divisor 除数
 *
 * @return 向零截断的商
 *
 * @details 先按 do_abs 取绝对值做无符号除法，再由 value 与 divisor 的
 *          符号决定结果是否为负。
 *
 * @note value * divisor 用于判断符号，两个大数相乘会溢出（未定义行为），
 *       且 INT64_MIN 取绝对值同样溢出。属代码现状，本批仅登记不改。
 */

static inline int64_t sdiv64(int64_t value, int64_t divisor)
{
    uint64_t r;

    if ((value * divisor) < 0) {
        return -do_udiv64(do_abs(value), do_abs(divisor), &r);
    } else { /* positive value */
        return do_udiv64(do_abs(value), do_abs(divisor), &r);
    }
}

/**
 * @brief 有符号 64 位取模
 *
 * @param[in] value   被除数
 * @param[in] divisor 除数
 *
 * @return 余数，符号与被除数 value 相同（向零截断除法的余数）
 *
 * @note 对 INT64_MIN 取绝对值会溢出（未定义行为）。属代码现状，本批仅登记不改。
 */

static inline int64_t smod64(int64_t value, int64_t divisor)
{
    uint64_t r;
    do_udiv64(do_abs(value), do_abs(divisor), &r);

    if (value < 0) {
        return -r;
    } else { /* positive value */
        return r;
    }
}

extern uint32_t do_udiv32(uint32_t dividend, uint32_t divisor, uint32_t *remainder);

/**
 * @brief 无符号 32 位除法
 *
 * @param[in] value   被除数
 * @param[in] divisor 除数
 *
 * @return value / divisor 的商
 *
 * @details 内部转调 do_udiv32，余数被丢弃。divisor 为 0 时行为未定义。
 */

static inline uint32_t udiv32(uint32_t value, uint32_t divisor)
{
    uint32_t r;
    return do_udiv32(value, divisor, &r);
}

/**
 * @brief 无符号 32 位取模
 *
 * @param[in] value   被除数
 * @param[in] divisor 除数
 *
 * @return value % divisor 的余数
 *
 * @details 内部用 do_udiv32 求商并丢弃，只返回余数。
 */

static inline uint32_t umod32(uint32_t value, uint32_t divisor)
{
    uint32_t r;
    do_udiv32(value, divisor, &r);
    return r;
}

/**
 * @brief 有符号 32 位除法
 *
 * @param[in] value   被除数
 * @param[in] divisor 除数
 *
 * @return 向零截断的商
 *
 * @details 先取绝对值做无符号除法，再按符号决定是否取负。
 *
 * @note value * divisor 的符号判断可能溢出（未定义行为），INT32_MIN 取
 *       绝对值也溢出。属代码现状，本批仅登记不改。
 */

static inline int32_t sdiv32(int32_t value, int32_t divisor)
{
    uint32_t r;

    if ((value * divisor) < 0) {
        return -do_udiv32(do_abs(value), do_abs(divisor), &r);
    } else { /* positive value */
        return do_udiv32(do_abs(value), do_abs(divisor), &r);
    }
}

/**
 * @brief 有符号 32 位取模
 *
 * @param[in] value   被除数
 * @param[in] divisor 除数
 *
 * @return 余数，符号与被除数 value 相同
 *
 * @note 对 INT32_MIN 取绝对值会溢出（未定义行为）。属代码现状，本批仅登记不改。
 */

static inline int32_t smod32(int32_t value, int32_t divisor)
{
    uint32_t r;
    do_udiv32(do_abs(value), do_abs(divisor), &r);

    if (value < 0) {
        return -r;
    } else { /* positive value */
        return r;
    }
}

#else

#include <arch_math.h>

/** Unsigned 64-bit divison.
 *  Prototype: uint64_t udiv64(uint64_t value, uint64_t divisor)
 */
#define udiv64(value, divisor) arch_udiv64(value, divisor)

/** Unsigned 64-bit modulus.
 *  Prototype: uint64_t umod64(uint64_t value, uint64_t divisor)
 */
#define umod64(value, divisor) arch_umod64(value, divisor)

/** Signed 64-bit divison.
 *  Prototype: int64_t sdiv64(int64_t value, int64_t divisor)
 */
#define sdiv64(value, divisor) arch_sdiv64(value, divisor)

/** Signed 64-bit modulus.
 *  Prototype: int64_t smod64(int64_t value, int64_t divisor)
 */
#define smod64(value, divisor) arch_smod64(value, divisor)

/** Unsigned 32-bit divison.
 *  Prototype: uint32_t udiv32(uint32_t value, uint32_t divisor)
 */
#define udiv32(value, divisor) arch_udiv32(value, divisor)

/** Unsigned 32-bit modulus.
 *  Prototype: uint32_t umod32(uint32_t value, uint32_t divisor)
 */
#define umod32(value, divisor) arch_umod32(value, divisor)

/** Signed 32-bit divison.
 *  Prototype: int32_t sdiv32(int32_t value, int32_t divisor)
 */
#define sdiv32(value, divisor) arch_sdiv32(value, divisor)

/** Signed 32-bit modulus.
 *  Prototype: int32_t smod32(int32_t value, int32_t divisor)
 */
#define smod32(value, divisor) arch_smod32(value, divisor)

#endif

/* Unsigned integer round-up macros */
#define DIV_ROUND_UP(n, d) udiv64(((n) + (d) - 1), (d))
#define DIV_ROUND_UP_ULL(ll, d)                                                                                                                      \
    ({                                                                                                                                               \
        uint64_t _t = (ll) + (d) - 1;                                                                                                                \
        _t          = udiv64(_t, d);                                                                                                                 \
        _t;                                                                                                                                          \
    })
#define DIV_ROUND_CLOSEST(n, d) udiv64(((n) + (d) / 2), (d))
#define DIV_ROUND_CLOSEST_ULL(ll, d)                                                                                                                 \
    ({                                                                                                                                               \
        uint64_t _t = (ll) + (d) / 2;                                                                                                                \
        _t          = udiv64(_t, d);                                                                                                                 \
        _t;                                                                                                                                          \
    })

/**
 * @brief 粗略计算整数平方根
 *
 * @param[in] x 待求平方根的整数
 *
 * @return x 的平方根的粗略近似值
 *
 * @details 只是一个非常粗糙的近似实现，不保证精确的 floor(sqrt(x))。
 */
uint64_t int_sqrt(uint64_t x);

/**
 * @brief 以 96 位中间结果计算 (a * b) / c
 *
 * @param[in] a 64 位被乘数
 * @param[in] b 32 位乘数
 * @param[in] c 32 位除数
 *
 * @return (a * b) / c 的 64 位结果
 *
 * @details 把 a 拆成高低两个 32 位半部，分别与 b 相乘得到 96 位乘积
 *          （rl 为低 64 位，rh 为高 32 位并累加 rl 的进位），再用
 *          udiv64/umod64 完成 96 位除以 32 位。
 *
 * @note c 为 0 时行为未定义；联合体按 __BYTE_ORDER 区分高低字布局，
 *       仅适用于 32 位半部可独立寻址的目标。属代码现状，本批仅登记不改。
 */
static inline uint64_t muldiv64(uint64_t a, uint32_t b, uint32_t c)
{
    union {
        uint64_t ll;

        struct {
#if __BYTE_ORDER == __LITTLE_ENDIAN
            uint32_t low, high;
#else
            uint32_t high, low;
#endif
        } l;
    } u, res;

    uint64_t rl, rh;

    u.ll = a;
    rl   = (uint64_t)u.l.low * (uint64_t)b;
    rh   = (uint64_t)u.l.high * (uint64_t)b;
    rh += (rl >> 32);
    res.l.high = udiv64(rh, c);
    res.l.low  = udiv64(((umod64(rh, c) << 32) + (rl & 0xffffffff)), c);
    return res.ll;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











uint64_t gcd(uint64_t a, uint64_t b);

#endif /* __MATHLIB_H__ */
