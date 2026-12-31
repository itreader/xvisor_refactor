/**
 * Copyright (c) 2013 Sukanto Ghosh.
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
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief arch specific delay routines
 */
#ifndef _ARCH_DELAY_H__
#define _ARCH_DELAY_H__

#include <vmm_types.h>

/**
 * @brief 低层空转延迟循环
 *
 * @param count 循环执行次数（每次递减并判断，直至减到 0）
 *
 * @details 汇编实现（cpu_delay.S）：sub + b.hi 组成的自减循环，
 *          不保证精确时间，仅用于粗粒度忙等待。
 */
void arch_delay_loop(uint64_t count);

/**
 * @brief 由延迟循环次数估算消耗的机器周期数
 *
 * @param count 延迟循环次数
 * @return 估算的机器周期数
 *
 * @details 汇编实现：ARM64 上按每次循环 3 个周期计算，
 *          即返回值 = count * 3。
 * @note 该换算比例与具体处理器相关
 */
uint64_t arch_delay_loop_cycles(uint64_t count);

#endif
