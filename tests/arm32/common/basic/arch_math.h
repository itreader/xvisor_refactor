/**
 * Copyright (c) 2011 Anup Patel.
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
 * @brief ARM32 basic 固件需要的数学运算（软件除法）接口
 *
 * @details basic 固件不带 C 运行库，编译选项是 `-msoft-float -marm`
 *          （见 `Makefile.inc`），所以这里用软件实现的长除法：真正的算法在
 *          `arch_math.c` 的 `do_udiv64()` / `do_udiv32()`（移位-比较-减法的
 *          恢复式除法），本头文件只给出 `arch_*` 内联包装，分别取商或余数，
 *          并在此基础上提供带符号的 32 位除法 `arch_sdiv32()`。
 *          这些包装是普通函数调用，**不是** GCC 运行库符号
 *          （`__aeabi_uidiv` / `__aeabi_ldivmod` / `__udivdi3` 等）的替换实现，
 *          代码里直接用 `/`、`%` 运算符仍会由 libgcc 提供除法。
 *          除数为 0 时底层例程进入 `for (;;)` 死循环而不是返回错误，
 *          调用方需自行保证除数非零。
 */

#ifndef __ARCH_MATH_H__
#define __ARCH_MATH_H__

#include <arch_types.h>

/** @brief 取有符号数的绝对值；对 `INT32_MIN` 求负是有符号溢出（未定义行为），且 `x` 会被展开两次 */
#define do_abs(x) ((x) < 0 ? -(x) : (x))

/**
 * @brief 64 位无符号除法的核心实现（定义在 `arch_math.c`）
 *
 * @details 商与余数一次算出：`remainder` 非空时写回余数，返回商。
 *          除数为 0 时内部是 `for (;;)` 死循环，永不返回。
 */
uint64_t do_udiv64(uint64_t dividend, uint64_t divisor, uint64_t *remainder);

/**
 * @brief 64 位无符号整除，只取商
 *
 * @details 转发到 `do_udiv64()` 并把余数指针传成 `NULL`，即丢弃余数。
 *          与直接用 `/` 运算符的区别在于本路径不依赖 libgcc 的
 *          `__aeabi_ldiv`；商本身不会溢出 64 位。
 * @param[in] value   被除数
 * @param[in] divisor 除数，必须非 0
 * @return `value / divisor` 的整数商（向下取整；无符号即截断）
 * @note `divisor == 0` 时 `do_udiv64()` 死循环，调用方均未判零（如
 *       `dhry_iter_per_sec()` 以实测耗时为除数、`generic_timer.c` 的时间换算
 *       以 `from` tick 数为除数）。属代码现状，本批仅登记不改。
 */
static inline uint64_t arch_udiv64(uint64_t value, uint64_t divisor)
{
    return do_udiv64(value, divisor, NULL);
}

/**
 * @brief 64 位无符号取模，只取余数
 *
 * @details 调用 `do_udiv64()` 并把余数写到局部变量 `remainder`，商被丢弃。
 *          代价与 `arch_udiv64()` 完全相同——跑的是同一个除法循环，
 *          只是取回的是另一个出参。
 * @param[in] value   被除数
 * @param[in] divisor 除数，必须非 0
 * @return `value % divisor`，范围 `[0, divisor - 1]`
 * @note `remainder` 未显式初始化，依赖 `do_udiv64()` 在所有非死循环路径上都
 *       写入 `*remainder`（该函数确实如此）；`divisor == 0` 同样死循环。
 *       属代码现状，本批仅登记不改。
 */
static inline uint64_t arch_umod64(uint64_t value, uint64_t divisor)
{
    uint64_t remainder;
    do_udiv64(value, divisor, &remainder);
    return remainder;
}

/**
 * @brief 32 位无符号除法的核心实现（定义在 `arch_math.c`）
 *
 * @details 算法与 `do_udiv64()` 相同（归一化 + 位反转 + 恢复式除法循环），
 *          只是宽度为 32 位；除数为 0 时 `for (;;)` 死循环。
 */
uint32_t do_udiv32(uint32_t dividend, uint32_t divisor, uint32_t *remainder);

/**
 * @brief 32 位无符号整除，只取商
 *
 * @details 调用 `do_udiv32()`，余数写进局部变量后即被丢弃（该变量未初始化，
 *          但 `do_udiv32()` 在所有正常返回路径上都会写入它）。
 * @param[in] value   被除数
 * @param[in] divisor 除数，必须非 0
 * @return `value / divisor` 的整数商；`value < divisor` 时为 0
 */
static inline uint32_t arch_udiv32(uint32_t value, uint32_t divisor)
{
    uint32_t remainder;
    return do_udiv32(value, divisor, &remainder);
}

/**
 * @brief 32 位无符号取模，只取余数
 *
 * @details 调用 `do_udiv32()` 取回余数，商被丢弃。典型用法是
 *          `tests/common/basic/serial/pl01x.c` 算波特率分频：先用
 *          `arch_udiv32()` 取整数分频，再用本函数取余数换算小数分频。
 * @param[in] value   被除数
 * @param[in] divisor 除数，必须非 0
 * @return `value % divisor`，范围 `[0, divisor - 1]`
 */
static inline uint32_t arch_umod32(uint32_t value, uint32_t divisor)
{
    uint32_t remainder;
    do_udiv32(value, divisor, &remainder);
    return remainder;
}

/**
 * @brief 32 位带符号整除（向零取整），只取商
 *
 * @details 先判断两根操作数是否异号：用 `(value * divisor) < 0` 这个符号测试，
 *          然后对两者取绝对值交给无符号的 `do_udiv32()`，异号时把商取负返回。
 *          余数在两个分支里都被丢弃（没有对应的 `arch_smod32()`）。
 *          唯一使用者是 `tests/common/basic/dhry_port.h` 的 `dhry_sdiv32()` 宏，
 *          由 Dhrystone 主程序 `dhry_1.c` 调用。
 * @param[in] value   被除数（有符号）
 * @param[in] divisor 除数（有符号），必须非 0
 * @return `value / divisor` 向零取整的结果；异号时为负
 * @note 判定符号用的是 32 位有符号乘法，溢出属未定义行为且会丢失符号信息：
 *       例如 `value = INT32_MIN`、`divisor = 2` 时乘积回绕成 0，被判为同号，
 *       返回 `+0x40000000` 而不是 `-0x40000000`。正确做法应比较
 *       `(value < 0) != (divisor < 0)`。属代码现状，本批仅登记不改。
 * @note `do_abs(INT32_MIN)` 仍是 `INT32_MIN`（求负溢出未定义），作为
 *       `uint32_t` 形参时按模 2^32 变成 0x80000000，恰好等于期望的绝对值，
 *       但这只是巧合而非有意的实现。属代码现状，本批仅登记不改。
 * @note `do_udiv32()` 返回 `uint32_t`，此处隐式转成 `int32_t`：商的绝对值超过
 *       `INT32_MAX` 时（如 `INT32_MIN / -1` 的数学结果 2^31）是实现定义的截断。
 *       `divisor` 为 0 时同无符号版本，`do_udiv32()` 内部死循环而不报错。
 *       属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline int32_t arch_sdiv32(int32_t value, int32_t divisor)
{
    uint32_t remainder;

    if ((value * divisor) < 0) {
        return -do_udiv32(do_abs(value), do_abs(divisor), &remainder);
    } else { /* positive value */
        return do_udiv32(do_abs(value), do_abs(divisor), &remainder);
    }
}

#endif /* __ARCH_MATH_H__ */
