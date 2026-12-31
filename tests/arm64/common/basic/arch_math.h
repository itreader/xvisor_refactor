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
 * @brief ARM64 版 basic 测试固件的基础整数运算
 *
 * @details 一组 `static inline` 的无符号/有符号除法与取余封装，供
 *          `basic_printf()`/`basic_ulonglong2str()`（`do_udiv64()`）、
 *          串口波特率分频（`arch_udiv32()`/`arch_umod32()`）、
 *          Generic Timer 周期换算（`arch_udiv64()`）以及 Dhrystone 计时
 *          （`dhry_port.h` 把 `dhry_sdiv32()` 映射到 `arch_sdiv32()`）使用。
 *
 *          与 arm32 版的关键差异：arm32 的 `do_udiv64()`/`do_udiv32()` 是
 *          `arch_math.c` 里的软件除法（移位试商），除数为 0 时直接
 *          `for (;;)` 挂死；本架构只做一次 C 的 `/` 与 `%`，由编译器生成
 *          AArch64 的 `udiv`/`sdiv`（构建带 `-mgeneral-regs-only`，不会用
 *          SIMD）。按架构规定，`udiv`/`sdiv` 的除数为 0 或有符号溢出时
 *          结果为 0 且不产生异常，因此本头文件的除法永远不会陷入。
 * @note 这些函数都是 `static inline` 而非宏，当前 basic 固件的
 *       `FW_CFLAGS`（`tests/common/basic/Makefile.inc`）不带任何 `-O`
 *       选项，等价 `-O0`，因此实际仍会生成函数并调用，只有开优化后才
 *       会展开。属代码现状，本批仅登记不改。
 */

#ifndef __ARCH_MATH_H__
#define __ARCH_MATH_H__

#include <arch_types.h>

/**
 * @brief 取整数绝对值的宏
 * @details 供 `arch_sdiv32()` 在"先定符号、再按绝对值相除"的算法里使用。
 * @note 三个 `(x)` 展开位置会多次求值，传入带副作用的表达式（如
 *       `do_abs(i++)`）结果不可用；对最小负数（`int32_t` 的
 *       `INT_MIN`）取负是有符号溢出，得到的仍是自身，绝对值并不成立。
 *       宏也没有 `#undef` 保护，包含本头文件后可能与其它同名宏冲突。
 *       属代码现状，本批仅登记不改。
 */
#define do_abs(x) ((x) < 0 ? -(x) : (x))

/**
 * @brief 无符号 64 位整除
 * @details 直接写成 C 的 `/`，在 AArch64 上编译为一条 `udiv`，商向零截断。
 * @param[in] value   被除数
 * @param[in] divisor 除数
 * @return `value / divisor` 的商；`divisor` 为 0 时按硬件规定得 0，不产生异常
 */
static inline uint64_t arch_udiv64(uint64_t value, uint64_t divisor)
{
    return (value / divisor);
}

/**
 * @brief 无符号 64 位取余
 * @details 写成 C 的 `%`，编译器展开为 `udiv` 求商后用 `msub` 回算余数，
 *          即 `value - (value / divisor) * divisor`。
 * @param[in] value   被除数
 * @param[in] divisor 除数
 * @return `value % divisor` 的余数；`divisor` 为 0 时商为 0，因而余数等于
 *         `value` 本身（属实现相关结果，调用者不应依赖）
 */
static inline uint64_t arch_umod64(uint64_t value, uint64_t divisor)
{
    return (value % divisor);
}

/**
 * @brief 一次调用同时拿到 64 位除法的商与可选余数
 * @details `remainder` 非空时先调 `arch_umod64()` 取余写入，再调
 *          `arch_udiv64()` 返回商；两者操作数相同，开优化后同一条
 *          `udiv` 会被复用，`-O0` 下则是两次除法。与 arm32 版同名函数的
 *          区别：arm32 是 `arch_math.c` 里的软件除法（extern 声明），
 *          这里在本架构只有 inline 定义。
 * @param[in]  value     被除数
 * @param[in]  divisor   除数
 * @param[out] remainder 存放余数的地址，允许为 `NULL` 表示不要余数
 * @return 商的截断结果；`divisor` 为 0 时为 0
 */
static inline uint64_t do_udiv64(uint64_t value, uint64_t divisor, uint64_t *remainder)
{
    if (remainder) {
        *remainder = arch_umod64(value, divisor);
    }

    return arch_udiv64(value, divisor);
}

/**
 * @brief 无符号 32 位整除
 * @details C 的 `/`，编译为 32 位 `udiv`，商向零截断。现有调用者是串口
 *          驱动的波特率分频计算（`tests/common/basic/serial/pl01x.c`、
 *          `imx.c`）。
 * @param[in] value   被除数
 * @param[in] divisor 除数
 * @return `value / divisor` 的商；`divisor` 为 0 时得 0，不产生异常
 */
static inline uint32_t arch_udiv32(uint32_t value, uint32_t divisor)
{
    return (value / divisor);
}

/**
 * @brief 无符号 32 位取余
 * @details C 的 `%`，展开为 `udiv` + `msub`。`pl01x.c` 用它取波特率分频的
 *          小数部分。
 * @param[in] value   被除数
 * @param[in] divisor 除数
 * @return `value % divisor` 的余数；`divisor` 为 0 时商为 0，余数即
 *         `value` 本身（属实现相关结果，不应依赖）
 */
static inline uint32_t arch_umod32(uint32_t value, uint32_t divisor)
{
    return (value % divisor);
}

/**
 * @brief 一次调用同时拿到 32 位除法的商与可选余数
 * @details 与 `do_udiv64()` 同构：`remainder` 非空时先经 `arch_umod32()`
 *          写回余数，再返回 `arch_udiv32()` 的商。调用者如 `imx_gpt.c`
 *          用它把微秒折算成计数器 tick，除数取 `GPT_FREQ / 1000`。
 * @param[in]  value     被除数
 * @param[in]  divisor   除数
 * @param[out] remainder 存放余数的地址，允许为 `NULL` 表示不要余数
 * @return 商的截断结果；`divisor` 为 0 时为 0
 */
static inline uint32_t do_udiv32(uint32_t value, uint32_t divisor, uint32_t *remainder)
{
    if (remainder) {
        *remainder = arch_umod32(value, divisor);
    }

    return arch_udiv32(value, divisor);
}

/**
 * @brief 有符号 32 位整除（先定符号、再按绝对值相除）
 * @details 算法是：若 `value * divisor` 为负则商取负，值为
 *          `do_abs(value) / do_abs(divisor)`；否则直接取绝对值相除。
 *          这里的 `/` 仍是 `int32_t` 的有符号除法（编译为 `sdiv`），只是
 *          两个操作数已被 `do_abs()` 变成非负，故数值上等价于无符号除法，
 *          结果向零截断。`dhry_port.h` 把 Dhrystone 的 `dhry_sdiv32()`
 *          映射到本函数。
 * @param[in] value   被除数（有符号）
 * @param[in] divisor 除数（有符号）
 * @return 商的截断结果，符号由两操作数是否异号决定
 * @note 判符号用的 `value * divisor` 是 32 位有符号乘法，操作数绝对值较大
 *       时会溢出（有符号溢出属未定义行为），符号可能算反；正确做法是判
 *       两操作数的符号位是否相异。属代码现状，本批仅登记不改。
 * @note `do_abs()` 对 `INT_MIN` 取负同样溢出，返回值仍是 `INT_MIN`，
 *       此时绝对值路径的结果不可信；`divisor` 为 0 时按 AArch64 `sdiv`
 *       的语义得 0，不产生异常。
 *       属代码现状，本批仅登记不改。
 * @note 只提供 32 位有符号版本，没有对应的 64 位实现，也不返回余数。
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
