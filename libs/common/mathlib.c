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
 * @file mathlib.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 常用数学运算的软件实现
 */

#include <libs/bitops.h>
#include <libs/mathlib.h>

#if !defined(ARCH_HAS_DIVISON_OPERATION)

static const unsigned char byte_reverse_table[] = {
    0x00, 0x80, 0x40, 0xC0, 0x20, 0xA0, 0x60, 0xE0, 0x10, 0x90, 0x50, 0xD0, 0x30, 0xB0, 0x70, 0xF0, 0x08, 0x88, 0x48, 0xC8, 0x28, 0xA8, 0x68, 0xE8,
    0x18, 0x98, 0x58, 0xD8, 0x38, 0xB8, 0x78, 0xF8, 0x04, 0x84, 0x44, 0xC4, 0x24, 0xA4, 0x64, 0xE4, 0x14, 0x94, 0x54, 0xD4, 0x34, 0xB4, 0x74, 0xF4,
    0x0C, 0x8C, 0x4C, 0xCC, 0x2C, 0xAC, 0x6C, 0xEC, 0x1C, 0x9C, 0x5C, 0xDC, 0x3C, 0xBC, 0x7C, 0xFC, 0x02, 0x82, 0x42, 0xC2, 0x22, 0xA2, 0x62, 0xE2,
    0x12, 0x92, 0x52, 0xD2, 0x32, 0xB2, 0x72, 0xF2, 0x0A, 0x8A, 0x4A, 0xCA, 0x2A, 0xAA, 0x6A, 0xEA, 0x1A, 0x9A, 0x5A, 0xDA, 0x3A, 0xBA, 0x7A, 0xFA,
    0x06, 0x86, 0x46, 0xC6, 0x26, 0xA6, 0x66, 0xE6, 0x16, 0x96, 0x56, 0xD6, 0x36, 0xB6, 0x76, 0xF6, 0x0E, 0x8E, 0x4E, 0xCE, 0x2E, 0xAE, 0x6E, 0xEE,
    0x1E, 0x9E, 0x5E, 0xDE, 0x3E, 0xBE, 0x7E, 0xFE, 0x01, 0x81, 0x41, 0xC1, 0x21, 0xA1, 0x61, 0xE1, 0x11, 0x91, 0x51, 0xD1, 0x31, 0xB1, 0x71, 0xF1,
    0x09, 0x89, 0x49, 0xC9, 0x29, 0xA9, 0x69, 0xE9, 0x19, 0x99, 0x59, 0xD9, 0x39, 0xB9, 0x79, 0xF9, 0x05, 0x85, 0x45, 0xC5, 0x25, 0xA5, 0x65, 0xE5,
    0x15, 0x95, 0x55, 0xD5, 0x35, 0xB5, 0x75, 0xF5, 0x0D, 0x8D, 0x4D, 0xCD, 0x2D, 0xAD, 0x6D, 0xED, 0x1D, 0x9D, 0x5D, 0xDD, 0x3D, 0xBD, 0x7D, 0xFD,
    0x03, 0x83, 0x43, 0xC3, 0x23, 0xA3, 0x63, 0xE3, 0x13, 0x93, 0x53, 0xD3, 0x33, 0xB3, 0x73, 0xF3, 0x0B, 0x8B, 0x4B, 0xCB, 0x2B, 0xAB, 0x6B, 0xEB,
    0x1B, 0x9B, 0x5B, 0xDB, 0x3B, 0xBB, 0x7B, 0xFB, 0x07, 0x87, 0x47, 0xC7, 0x27, 0xA7, 0x67, 0xE7, 0x17, 0x97, 0x57, 0xD7, 0x37, 0xB7, 0x77, 0xF7,
    0x0F, 0x8F, 0x4F, 0xCF, 0x2F, 0xAF, 0x6F, 0xEF, 0x1F, 0x9F, 0x5F, 0xDF, 0x3F, 0xBF, 0x7F, 0xFF};

/**
 * @brief 求 64 位数值有效位宽的上界 (按偶数对齐)
 *
 * @details 逐级用掩码判断高半区是否有置位, 命中则累加对应位宽并右移,
 *          结果是不小于 value 真实位宽的最小偶数值, value 为 0 时返回 0。
 *          除法实现依赖该值作为移位数, 偏大只会多迭代几次, 不影响正确性。
 *
 * @param[in] value 待分析的 64 位数值
 *
 * @return value 有效位宽的上界 (0 到 64 之间的偶数)
 *
 * @note 函数名暗示 fls 语义, 但返回值与标准 fls() 并不相同
 *       (例如 value 为 1 时返回 2)。属代码现状，本批仅登记不改。
 */

static inline uint32_t do_fls64(uint64_t value)
{
    uint32_t num_bits = 0;

    if (value & 0xFFFF000000000000ULL) {
        num_bits += 16;
        value = value >> 16;
    }

    if (value & 0x0000FFFF00000000ULL) {
        num_bits += 16;
        value = value >> 16;
    }

    if (value & 0x00000000FFFF0000ULL) {
        num_bits += 16;
        value = value >> 16;
    }

    if (value & 0x000000000000FF00ULL) {
        num_bits += 8;
        value = value >> 8;
    }

    if (value & 0x00000000000000F0ULL) {
        num_bits += 4;
        value = value >> 4;
    }

    if (value & 0x000000000000000CULL) {
        num_bits += 2;
        value = value >> 2;
    }

    if (value & 0x0000000000000003ULL) {
        num_bits += 2;
        value = value >> 2;
    }

    return num_bits;
}

/**
 * @brief 软件实现 64 位无符号除法
 *
 * @details 先把被除数左移使最高有效位对齐到 64 位顶端, 再整体按位反转,
 *          于是可从低位开始逐位做移位相减式的长除法, 得到商与余数;
 *          被除数小于等于除数时直接给出 0 或 1 的特例结果。
 *          用于架构没有硬件除法指令的场合。
 *
 * @param[in] dividend 被除数
 * @param[in] divisor 除数
 * @param[out] remainder 可选, 非 NULL 时写入余数
 *
 * @return 商
 *
 * @note divisor 为 0 时进入空死循环而不会返回, 调用者必须自行保证除数非零。
 *       属代码现状，本批仅登记不改。
 */

uint64_t do_udiv64(uint64_t dividend, uint64_t divisor, uint64_t *remainder)
{
    uint32_t          num_bits;
    register uint8_t *p, *q;
    uint64_t          quotient, remaind;

    if (divisor == 0) {
        for (;;) {
        }
    }

    if (dividend <= divisor) {
        remaind = divisor - dividend;

        if (remainder) {
            *remainder = (remaind) ? dividend : 0;
        }

        return (remaind) ? 0 : 1;
    }

    remaind  = 0;
    num_bits = do_fls64(dividend);
    dividend = dividend << (64 - num_bits);
    p        = (uint8_t *)&dividend;
    q        = (uint8_t *)&quotient;
    q[7]     = byte_reverse_table[p[0]];
    q[6]     = byte_reverse_table[p[1]];
    q[5]     = byte_reverse_table[p[2]];
    q[4]     = byte_reverse_table[p[3]];
    q[3]     = byte_reverse_table[p[4]];
    q[2]     = byte_reverse_table[p[5]];
    q[1]     = byte_reverse_table[p[6]];
    q[0]     = byte_reverse_table[p[7]];
    dividend = quotient;
    quotient = 0;

    while (num_bits) {
        remaind  = (remaind << 1) | (dividend & 0x1);
        dividend = dividend >> 1;

        if (remaind < divisor) {
            quotient = ((quotient) << 1) | 0;
        } else {
            quotient = ((quotient) << 1) | 1;
            remaind  = remaind - divisor;
        }

        num_bits--;
    }

    if (remainder) {
        *remainder = remaind;
    }

    return quotient;
}

/**
 * @brief 求 32 位数值有效位宽的上界 (按偶数对齐)
 *
 * @details 与 do_fls64() 相同的逐级掩码判定方式, 只是位宽为 32 位;
 *          返回值不小于 value 真实位宽且为偶数, value 为 0 时返回 0。
 *
 * @param[in] value 待分析的 32 位数值
 *
 * @return value 有效位宽的上界 (0 到 32 之间的偶数)
 */

static inline uint32_t do_fls32(uint32_t value)
{
    uint32_t num_bits = 0;

    if (value & 0xFFFF0000) {
        num_bits += 16;
        value = value >> 16;
    }

    if (value & 0x0000FF00) {
        num_bits += 8;
        value = value >> 8;
    }

    if (value & 0x000000F0) {
        num_bits += 4;
        value = value >> 4;
    }

    if (value & 0x0000000C) {
        num_bits += 2;
        value = value >> 2;
    }

    if (value & 0x00000003) {
        num_bits += 2;
        value = value >> 2;
    }

    return num_bits;
}

/**
 * @brief 软件实现 32 位无符号除法
 *
 * @details 与 do_udiv64() 相同的算法: 先左移对齐最高有效位, 按位反转后
 *          从低位逐位做移位相减的长除法, 同时得到商和余数。
 *
 * @param[in] dividend 被除数
 * @param[in] divisor 除数
 * @param[out] remainder 可选, 非 NULL 时写入余数
 *
 * @return 商
 *
 * @note divisor 为 0 时进入空死循环而不会返回, 调用者必须自行保证除数非零。
 *       属代码现状，本批仅登记不改。
 */

uint32_t do_udiv32(uint32_t dividend, uint32_t divisor, uint32_t *remainder)
{
    register uint8_t *p, *q;
    uint32_t          num_bits, quotient, remaind;

    if (divisor == 0) {
        for (;;) {
        }
    }

    if (dividend <= divisor) {
        remaind = divisor - dividend;

        if (remainder) {
            *remainder = (remaind) ? dividend : 0;
        }

        return (remaind) ? 0 : 1;
    }

    remaind  = 0;
    num_bits = do_fls32(dividend);
    dividend = dividend << (32 - num_bits);
    p        = (uint8_t *)&dividend;
    q        = (uint8_t *)&quotient;
    q[3]     = byte_reverse_table[p[0]];
    q[2]     = byte_reverse_table[p[1]];
    q[1]     = byte_reverse_table[p[2]];
    q[0]     = byte_reverse_table[p[3]];
    dividend = quotient;
    quotient = 0;

    while (num_bits) {
        remaind  = (remaind << 1) | (dividend & 0x1);
        dividend = dividend >> 1;

        if (remaind < divisor) {
            quotient = ((quotient) << 1) | 0;
        } else {
            quotient = ((quotient) << 1) | 1;
            remaind  = remaind - divisor;
        }

        num_bits--;
    }

    if (remainder) {
        *remainder = remaind;
    }

    return quotient;
}

#endif

/**
 * @brief 计算 64 位无符号整数的平方根 (向下取整)
 *
 * @details 采用逐位求根的经典算法: 从不超过 x 的最大 4 的幂开始,
 *          每次尝试用当前候选根加上 one, 能减去则保留, 随后不断缩小
 *          one 直到 1 为止。
 *
 * @param[in] x 被开方数
 *
 * @return floor(sqrt(x))
 *
 * @note 初始 one 用 1UL << (BITS_PER_LONG - 2) 计算, 在 BITS_PER_LONG 为 32
 *       的架构上起点只有 2^30, 导致 x >= 2^32 时结果被截断为 65535。
 *       属代码现状，本批仅登记不改。
 */

uint64_t int_sqrt(uint64_t x)
{
    uint64_t op, res, one;

    op  = x;
    res = 0;

    one = 1UL << (BITS_PER_LONG - 2);

    while (one > op) {
        one >>= 2;
    }

    while (one != 0) {
        if (op >= res + one) {
            op  = op - (res + one);
            res = res + 2 * one;
        }

        res /= 2;
        one /= 4;
    }

    return res;
}

/**
 * @brief 计算两个 64 位无符号整数的最大公约数
 *
 * @details 先交换使 a >= b, 再用辗转相除法 (欧几里得算法) 迭代求余,
 *          余数为 0 时除数即为最大公约数。
 *
 * @param[in] a 第一个数
 * @param[in] b 第二个数
 *
 * @return 两数的最大公约数; gcd(0, 0) 返回 0
 */
uint64_t gcd(uint64_t a, uint64_t b)
{
    uint64_t r;

    if (a < b) {
        uint64_t t = a;
        a          = b;
        b          = t;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!b) {
        return a;
    }

    while ((r = umod64(a, b)) != 0) {
        a = b;
        b = r;
    }

    return b;
}
