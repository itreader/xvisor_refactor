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
 * @file arch_math.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM32 basic 固件的软件无符号长除法实现
 *
 * @details 不依赖任何除法指令，用"归一化 + 整字位反转 + 恢复式（restoring）
 *          移位-比较-减法循环"实现 64 位与 32 位无符号除法，商和余数一次算完。
 *          `do_fls64()` / `do_fls32()` 求被除数的位宽，`byte_reverse_table[]`
 *          按字节查表完成整字位反转，使循环可以从最低位开始逐个取出被除数
 *          从最高位起的比特。
 *          本文件只提供 `do_udiv64()` / `do_udiv32()` 两个非静态函数，调用者是
 *          `arch_math.h` 里的 `arch_udiv*()` / `arch_umod*()` / `arch_sdiv32()`
 *          内联包装；它们**不是** GCC 运行库符号（`__udivdi3`、`__aeabi_uidivmod`
 *          等）的替换实现，代码里直接用 `/`、`%` 仍由 libgcc 负责。
 *          除数为 0 的处理是 `for (;;)` 死循环，既不返回也不报错。
 */

#include <arch_math.h>

/**
 * @brief 256 字节的位序反转查找表
 *
 * @details `byte_reverse_table[i]` 是把 `i` 的 8 个比特左右翻转后的值
 *          （如 `0x01 -> 0x80`、`0x02 -> 0x40`、`0xFF -> 0xFF`）。
 *          除法里配合"高低字节地址对调 + 每字节查表"就能一次完成 32/64 位
 *          整字的位反转；按 `uint8_t *` 逐字节读写整型对象在大小端两种字节序下
 *          都得到同样的反转结果。
 */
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
 * @brief 求 64 位数的有效位宽（向上取整到偶数）
 *
 * @details 二分式试探：依次用覆盖 bit63:48、bit47:32、bit31:16、bit15:8、
 *          bit7:4、bit3:2、bit1:0 的掩码判断最高置位落在哪一段，命中就累加
 *          该段的位偏移并把 `value` 右移相应位数，最多累加到 64。
 *          由于最低两级都用 `+2` 判定（掩码 `0x0C` 与 `0x03`），返回值总是偶数：
 *          `value = 0` 返回 0，`1..3` 返回 2，`4..15` 返回 4，`16..63` 返回 6，
 *          依此类推，即真实位宽向上取整到最近的偶数（最多多算 1 位）。
 * @param[in] value 待求位宽的 64 位无符号数
 * @return 有效位宽（偶数，范围 0..64），非精确的"最高置位位置"
 * @note 与 Linux 内核的 `fls64()`（返回 1 基的最高置位位置，0 时返回 0）定义
 *       不同，把它当通用 `fls` 用会偏大。本文件唯一使用者 `do_udiv64()` 恰好
 *       能容忍这一偏差：多出来的那一轮循环先读到 0，商左移补 0 不改变结果。
 *       属代码现状，本批仅登记不改。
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
 * @brief 64 位无符号除法，一次算出商和余数（不使用除法指令）
 *
 * @details 分三步：
 *          - 快速路径：`divisor == 0` 直接 `for (;;)` 死循环；
 *            `dividend <= divisor` 时跳过主循环，令 `remaind = divisor - dividend`，
 *            它为 0（即两者相等）则商 1、余数 0，否则商 0、余数 `dividend`。
 *          - 归一化与位反转：`num_bits = do_fls64(dividend)`（真实位宽向上取整
 *            到偶数），把 `dividend` 左移 `64 - num_bits` 使最高置位贴近 bit63，
 *            再用 `byte_reverse_table[]` 按字节反转整个 64 位字——反转结果先借
 *            `quotient` 的 8 个字节落地，然后赋回 `dividend`，`quotient` 清零。
 *            这样主循环每次取 `dividend & 0x1` 得到的就是"从原最高位开始"的下一位。
 *          - 恢复式除法：循环 `num_bits` 轮，`remaind = (remaind << 1) | 下一位`，
 *            若 `remaind >= divisor` 则商左移后补 1 并 `remaind -= divisor`，
 *            否则商左移补 0；循环结束时 `remaind` 恒小于 `divisor`。
 *          `num_bits` 可能比真实位宽多 1（位宽为奇数时），多出的首轮读到的是 0，
 *          只会给商补一个前导 0，不影响结果。
 * @param[in]     dividend  被除数
 * @param[in]     divisor   除数，必须非 0
 * @param[out]    remainder 余数输出指针，允许为 `NULL` 表示不关心余数；
 *                          非空时在返回前一定被写入
 * @return 整数商；`dividend < divisor` 时为 0，相等时为 1
 * @note 除数为 0 时是 `for (;;)` 空循环：不返回、不产生异常也不设错误码，
 *       调用方（如 `dhry_iter_per_sec()` 用实测耗时作除数）均未判零，
 *       一旦传入 0 整个固件静默挂死。属代码现状，本批仅登记不改。
 * @note `quotient` 在用作位反转暂存区之前未初始化：8 个字节全部由
 *       `byte_reverse_table[]` 写入后才被读出，因此不是未初始化读取，
 *       但这种通过 `uint8_t *` 别名整型对象的写法属于实现定义行为。
 *       属代码现状，本批仅登记不改。
 * @note `dividend == 0` 时 `do_fls64()` 返回 0，其后的 `dividend << (64 - num_bits)`
 *       会构成移位量 ≥ 64 的未定义行为；不过 `dividend <= divisor` 的快速路径
 *       已先把它拦下（0 总不大于非零除数），实际执行不到。属代码现状，本批仅登记不改。
 * @note 主循环按位串行，最坏 64 轮，源码中保留英文 `FIXME`：该循环应改写为
 *       架构汇编实现。函数是普通 C 函数（非编译器运行库符号），
 *       仅由 `arch_math.h` 的 `arch_udiv64()` / `arch_umod64()` 调用。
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

    /* FIXME: Division loop has to be in arch specific assembly code */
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
 * @brief 求 32 位数的有效位宽（向上取整到偶数）
 *
 * @details `do_fls64()` 的 32 位版本，分级掩码少一层：依次试探覆盖
 *          bit31:16、bit15:8、bit7:4、bit3:2、bit1:0 的段位，命中即累加偏移
 *          并右移。末两级同样各加 2，因此返回值恒为偶数：`value = 0` 返回 0，
 *          `1..3` 返回 2，`4..15` 返回 4，`16..63` 返回 6，依此类推，最大 32。
 * @param[in] value 待求位宽的 32 位无符号数
 * @return 有效位宽（偶数，范围 0..32），非精确的"最高置位位置"
 * @note 与内核 `fls()` 定义不同（会偏大 1 位），仅在被 `do_udiv32()` 用作
 *       循环次数时是安全的——多出的首轮只读到 0 并给商补一个前导 0。
 *       属代码现状，本批仅登记不改。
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
 * @brief 32 位无符号除法，一次算出商和余数（不使用除法指令）
 *
 * @details 与 `do_udiv64()` 完全同构，宽度换成 32 位、位反转只查 4 个字节：
 *          - `divisor == 0` → `for (;;)` 死循环；
 *          - `dividend <= divisor` → 走快速路径直接给出商 0/1 与余数；
 *          - 否则 `num_bits = do_fls32(dividend)`，`dividend` 左移
 *            `32 - num_bits` 归一化后按字节查 `byte_reverse_table[]` 完成整字
 *            位反转（暂存于 `quotient` 再赋回），`quotient` 清零；
 *          - 循环 `num_bits` 轮恢复式除法：余数左移并入被除数的下一位
 *            （自原最高位起），够减则商补 1 并减去除数，否则商补 0。
 * @param[in]  dividend  被除数
 * @param[in]  divisor   除数，必须非 0
 * @param[out] remainder 余数输出指针，允许为 `NULL`；非空时返回前必被写入
 * @return 整数商；`dividend < divisor` 时为 0，相等时为 1
 * @note 除数为 0 时静默死循环，与 `do_udiv64()` 同样的问题；调用方
 *       `arch_udiv32()` / `arch_umod32()` / `arch_sdiv32()` 都不校验除数。
 *       属代码现状，本批仅登记不改。
 * @note `num_bits == 0`（即 `dividend == 0`）时 `dividend << (32 - num_bits)`
 *       是移位量 32 的未定义行为，但该情形已被 `dividend <= divisor` 拦下。
 *       属代码现状，本批仅登记不改。
 * @note `quotient` 先被当作位反转的字节暂存区写满 4 字节后才读取，
 *       不构成未初始化读取；源码保留英文 `FIXME`（除法循环宜改为架构汇编）。
 *       本函数由 `arch_math.h` 的内联包装调用，不是 GCC 运行库符号。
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

    /* FIXME: Division loop has to be in arch specific assembly code */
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

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (remainder) {
        *remainder = remaind;
    }

    return quotient;
}
