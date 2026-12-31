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
 * @file arch_delay.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 体系结构相关的延时例程
 */
#ifndef _ARCH_DELAY_H__
#define _ARCH_DELAY_H__

#include <vmm_types.h>

/**
 * @brief 执行指定次数的底层延时循环
 *
 * @param count 延时循环的迭代次数
 */
void arch_delay_loop(uint64_t count);

/**
 * @brief 估算给定循环次数所对应的处理器周期数
 *
 * @param count 延时循环的迭代次数
 * @return 估算得到的周期数
 *
 * @note 该估算值可能与具体处理器实现相关。
 */
uint64_t arch_delay_loop_cycles(uint64_t count);

#endif
