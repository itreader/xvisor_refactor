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
 * @file riscv_timex.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief time 计数器寄存器的读取接口
 *
 * @details 通过 rdtime 指令读取 time CSR，为 32 位平台提供高/低字一致性
 *          读取，并提供通用定时器框架使用的 read_current_timer()。
 *
 * 本文件源码主要改编自 Linux 4.x 或更高版本的：
 * arch/riscv/include/asm/timex.h
 *
 * Copyright (C) 2012 Regents of the University of California
 *
 * 原始代码基于 GPL 许可证发布。
 */

#ifndef __RISCV_TIMEX_H__
#define __RISCV_TIMEX_H__

#include <vmm_compiler.h>
#include <vmm_types.h>

/** @brief time 计数器的周期计数类型 */
typedef uint64_t cycles_t;

/**
 * @brief 读取当前 time CSR 的计数值（内联版本）
 *
 * @return 当前的周期计数值
 */
static inline __notrace cycles_t get_cycles_inline(void)
{
    cycles_t n;

    __asm__ __volatile__("rdtime %0" : "=r"(n));
    return n;
}

/** @brief 获取当前周期计数的便捷宏 */
#define get_cycles get_cycles_inline

#ifdef CONFIG_64BIT
/**
 * @brief 读取 64 位的 time 计数值
 *
 * @return 当前的 64 位周期计数值
 */
static inline __notrace uint64_t get_cycles64(void)
{
    return get_cycles();
}
#else
/**
 * @brief 在 32 位平台上读取一致的 64 位 time 计数值
 *
 * @return 当前的 64 位周期计数值
 *
 * @details 依次读取高字、低字、高字；若前后两次高字不一致则重新读取，
 *          以避免计数器回绕导致高低字拼接错误。
 */
static inline __notrace uint64_t get_cycles64(void)
{
    uint32_t lo, hi, tmp;
    __asm__ __volatile__("1:\n"
                         "rdtimeh %0\n"
                         "rdtime %1\n"
                         "rdtimeh %2\n"
                         "bne %0, %2, 1b"
                         : "=&r"(hi), "=&r"(lo), "=&r"(tmp));
    return ((uint64_t)hi << 32) | lo;
}
#endif

/**
 * @brief 读取当前时间计数值
 *
 * @param timer_val 用于返回时间计数值的指针
 * @return 始终返回 0
 */
static inline int read_current_timer(uint64_t *timer_val)
{
    *timer_val = get_cycles();
    return 0;
}

#endif /* __RISCV_TIMEX_H__ */
