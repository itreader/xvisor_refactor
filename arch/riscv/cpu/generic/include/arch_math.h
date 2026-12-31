/**
 * Copyright (c) 2020 Western Digital Corporation or its affiliates.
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
 * @file arch_math.h
 * @author Anup Patel (anup.patel@wdc.com)
 * @brief 体系结构相关的数学运算函数
 *
 * @details RISC-V 提供硬件乘除法指令，因此 64 位整数除法与取模可直接
 * 由编译器生成对应指令，无需借助软件算法实现。
 */

#ifndef __ARCH_MATH_H__
#define __ARCH_MATH_H__

#include <vmm_types.h>

/**
 * @brief 无符号 64 位整数除法
 *
 * @param value 被除数
 * @param divisor 除数
 * @return value 除以 divisor 的商
 */
static inline uint64_t arch_udiv64(uint64_t value, uint64_t divisor)
{
    return value / divisor;
}

/**
 * @brief 无符号 64 位整数取模
 *
 * @param value 被除数
 * @param divisor 除数
 * @return value 除以 divisor 的余数
 */
static inline uint64_t arch_umod64(uint64_t value, uint64_t divisor)
{
    return value % divisor;
}

/**
 * @brief 有符号 64 位整数除法
 *
 * @param value 被除数
 * @param divisor 除数
 * @return value 除以 divisor 的商（向零取整）
 */
static inline int64_t arch_sdiv64(int64_t value, int64_t divisor)
{
    return value / divisor;
}

/**
 * @brief 有符号 64 位整数取模
 *
 * @param value 被除数
 * @param divisor 除数
 * @return value 除以 divisor 的余数
 */
static inline int64_t arch_smod64(int64_t value, int64_t divisor)
{
    return value % divisor;
}

/**
 * @brief 无符号 32 位整数除法
 *
 * @param value 被除数
 * @param divisor 除数
 * @return value 除以 divisor 的商
 */
static inline uint32_t arch_udiv32(uint32_t value, uint32_t divisor)
{
    return value / divisor;
}

/**
 * @brief 无符号 32 位整数取模
 *
 * @param value 被除数
 * @param divisor 除数
 * @return value 除以 divisor 的余数
 */
static inline uint32_t arch_umod32(uint32_t value, uint32_t divisor)
{
    return value % divisor;
}

/**
 * @brief 有符号 32 位整数除法
 *
 * @param value 被除数
 * @param divisor 除数
 * @return value 除以 divisor 的商（向零取整）
 */
static inline int32_t arch_sdiv32(int32_t value, int32_t divisor)
{
    return value / divisor;
}

/**
 * @brief 有符号 32 位整数取模
 *
 * @param value 被除数
 * @param divisor 除数
 * @return value 除以 divisor 的余数
 */
static inline int32_t arch_smod32(int32_t value, int32_t divisor)
{
    return value % divisor;
}

#endif /* __ARCH_MATH_H__ */
