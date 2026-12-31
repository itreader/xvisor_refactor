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
 * @file arch_delay.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief arch specific delay routines
 */
#ifndef _ARCH_DELAY_H__
#define _ARCH_DELAY_H__

#include <vmm_types.h>

/**
 * @brief 低层空转延迟循环（FIXME：尚未实现真正的定时延迟）
 *
 * 仅以自减空循环消耗时间，实际时长取决于 CPU 频率与编译器优化。
 *
 * @param count 循环次数（为 0 时行为由 --count 下溢决定，调用方应避免 0）
 */
static inline void arch_delay_loop(uint64_t count)
{
    while (--count) {
    }
}

/**
 * @brief 估算给定循环次数对应的周期数（FIXME：粗略估计）
 *
 * 当前按每循环约 2 个周期估算；该比例与处理器具体实现相关。
 *
 * @param count 延迟循环次数
 * @return 估算的总周期数（count * 2）
 */
static inline uint64_t arch_delay_loop_cycles(uint64_t count)
{
    return count * 2;
}

#endif
