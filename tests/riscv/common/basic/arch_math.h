/**
 * Copyright (c) 2019 Anup Patel.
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
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V basic 测试固件的常用整数运算封装
 *
 * @details 全部为 `static inline` 的除法/取模封装：无符号 64 位、
 *          32 位与有符号 32 位三类，商余一次求齐的 `do_udiv*()`
 *          变体以及绝对值宏 `do_abs()`。表达式直接交给 C 编译器，
 *          在带 M（或 A+Zmmul 之外的 mul/div）扩展的目标上生成
 *          `divu`/`remu` 等指令，否则落到编译器内置的软除例程。
 */

#ifndef __ARCH_MATH_H__
#define __ARCH_MATH_H__

#include <arch_types.h>

#define do_abs(x) ((x) < 0 ? -(x) : (x)) /**< 整数表达式取绝对值；参数被求值两次，且对类型最小值（如 `INT32_MIN`）取负是未定义行为 */

/**
 * @brief 无符号 64 位除法
 *
 * @details 直接由 `/` 运算符完成；在 RV64 上编译为 `divu` 指令。
 * @param[in] value   被除数
 * @param[in] divisor 除数
 * @return 商（向零截断）
 * @note 不检查除数为 0：RISC-V 规定除零不触发异常，`divu` 返回全 1
 *       的结果，属代码现状，本批仅登记不改。
 */
static inline uint64_t arch_udiv64(uint64_t value, uint64_t divisor)
{
    return (value / divisor);
}

/**
 * @brief 无符号 64 位取模
 *
 * @details 直接由 `%` 运算符完成；在 RV64 上编译为 `remu` 指令。
 * @param[in] value   被除数
 * @param[in] divisor 除数
 * @return 余数（符号与被除数相同，无符号即 `value - 商 × divisor`）
 * @note 除数为 0 时按 RISC-V 规范不触发异常，`rem`/`remu` 直接返回
 *       被除数本身，不做拦截。属代码现状，本批仅登记不改。
 */
static inline uint64_t arch_umod64(uint64_t value, uint64_t divisor)
{
    return (value % divisor);
}

/**
 * @brief 一次求得无符号 64 位除法的商与（可选的）余数
 *
 * @details 余数非空指针时经 `arch_umod64()` 写回，商由
 *          `arch_udiv64()` 返回；`remainder` 允许为 `NULL`，表示只要商。
 * @param[in]  value     被除数
 * @param[in]  divisor   除数
 * @param[out] remainder 余数输出指针，可为 `NULL`
 * @return 商（向零截断）
 */
static inline uint64_t do_udiv64(uint64_t value, uint64_t divisor, uint64_t *remainder)
{
    if (remainder) {
        *remainder = arch_umod64(value, divisor);
    }

    return arch_udiv64(value, divisor);
}

/**
 * @brief 无符号 32 位除法
 *
 * @details 直接由 `/` 运算符完成；RV64 目标上以 32 位 `w` 型指令
 *          （`divuw`）或等价的截断结果实现。
 * @param[in] value   被除数
 * @param[in] divisor 除数
 * @return 32 位商（向零截断）
 * @note 除数为 0 不报错，结果按指令语义为全 1。属代码现状，本批仅登记不改。
 */
static inline uint32_t arch_udiv32(uint32_t value, uint32_t divisor)
{
    return (value / divisor);
}

/**
 * @brief 无符号 32 位取模
 *
 * @details 直接由 `%` 运算符完成。
 * @param[in] value   被除数
 * @param[in] divisor 除数
 * @return 32 位余数
 * @note 除数为 0 时按 RISC-V 规范 `rem`/`remu` 返回被除数本身，
 *       不做拦截。属代码现状，本批仅登记不改。
 */
static inline uint32_t arch_umod32(uint32_t value, uint32_t divisor)
{
    return (value % divisor);
}

/**
 * @brief 一次求得无符号 32 位除法的商与（可选的）余数
 *
 * @details 与 `do_udiv64()` 同构：余数可选写回，商作返回值。
 * @param[in]  value     被除数
 * @param[in]  divisor   除数
 * @param[out] remainder 余数输出指针，可为 `NULL`
 * @return 32 位商（向零截断）
 */
static inline uint32_t do_udiv32(uint32_t value, uint32_t divisor, uint32_t *remainder)
{
    if (remainder) {
        *remainder = arch_umod32(value, divisor);
    }

    return arch_udiv32(value, divisor);
}

/**
 * @brief 有符号 32 位除法（向零截断）
 *
 * @details 先用乘积 `(value * divisor) < 0` 判断两操作数是否异号：
 *          异号则返回"绝对值相除"结果的相反数，同号（含同为负）直接
 *          返回绝对值相除的结果，因此商向零截断。
 * @param[in] value   被除数（有符号）
 * @param[in] divisor 除数（有符号）
 * @return 32 位有符号商（向零截断）
 * @note 判断异号的乘积 `(value * divisor)` 本身可能溢出 `int32_t`
 *       而触发未定义行为；`do_abs()` 对 `INT32_MIN` 取负同样是未定义
 *       行为，且未处理除数为 0。属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline int32_t arch_sdiv32(int32_t value, int32_t divisor)
{
    if ((value * divisor) < 0) {
        return -(do_abs(value) / do_abs(divisor));
    } else { /* positive value */
        return (do_abs(value) / do_abs(divisor));
    }
}

#endif /* __ARCH_MATH_H__ */
