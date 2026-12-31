/**
 * Copyright (c) 2018 Himanshu Chauhan.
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
 * @file tsc.h
 * @author Himanshu Chauhan (hchauhan@xvisor-x86.org)
 * @brief x86 Time Stamp Counter (TSC) related functions.
 */

#ifndef _TSC_H
#define _TSC_H

#include <processor.h>
#include <vmm_compiler.h>
#include <vmm_types.h>

typedef uint64_t cycles_t;

/**
 * @brief 读取当前 CPU 的时间戳计数器（TSC）值
 *
 * 通过 rdtscll 指令读取 64 位 TSC。
 *
 * @return TSC 的当前计数值（cycles_t，即 uint64_t）
 */
static __always_inline cycles_t get_tsc(void)
{
    cycles_t ret = 0;
    rdtscll(ret);
    return ret;
}

/**
 * @brief 序列化地读取时间戳计数器（TSC）值
 *
 * 先执行 __sync() 屏障，确保之前所有指令完成后才读取 TSC，
 * 避免乱序执行导致计数不准。
 *
 * @return TSC 的当前计数值（cycles_t，即 uint64_t）
 */
static __always_inline cycles_t get_tsc_serialized(void)
{
    __sync();
    return get_tsc();
}
#endif /* _TSC_H */
