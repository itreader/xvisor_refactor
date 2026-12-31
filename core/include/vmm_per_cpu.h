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
 * @file vmm_per_cpu.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Per-CPU 数据区接口
 *
 * @details 定义 Per-CPU 变量的声明/定义宏和访问宏，并提供 Per-CPU 数据区
 *          的初始化接口。SMP 模式下各 CPU 的数据区通过 __per_cpu_offset
 *          计算地址；UP 模式下直接访问静态变量。
 */

#ifndef __VMM_PERCPU_H__
#define __VMM_PERCPU_H__

#include <vmm_types.h>

/**
 * @brief 定义 Per-CPU 变量
 *
 * type 为变量类型，name 为变量名；变量放置在 __per_cpu 段中。
 */
#define DEFINE_PER_CPU(type, name)  __per_cpu __typeof__(type) per_cpu_##name

/**
 * @brief 声明在其他编译单元定义的 Per-CPU 变量
 *
 * type 为变量类型，name 为变量名。
 */
#define DECLARE_PER_CPU(type, name) extern __typeof__(type) per_cpu__##name

#ifdef CONFIG_SMP

#include <arch_smp.h>

/** @brief 各 CPU 的 Per-CPU 数据区相对基准地址的字节偏移 */
extern virtual_addr_t __per_cpu_offset[CONFIG_CPU_COUNT];

/**
 * @brief 在指针上叠加字节偏移
 *
 * ptr 为原始指针，off 为字节偏移；返回调整后的指针。
 */
#define RELOC_HIDE(ptr, off) ({ (typeof(ptr))((virtual_addr_t)(ptr) + (off)); })

/**
 * @brief 访问当前 CPU 的 Per-CPU 变量
 *
 * var 为 Per-CPU 变量名；地址由变量基址加上当前 CPU 的偏移得到。
 */
#define this_cpu(var)        (*RELOC_HIDE(&per_cpu_##var, __per_cpu_offset[arch_smp_id()]))

/**
 * @brief 访问指定 CPU 的 Per-CPU 变量
 *
 * var 为 Per-CPU 变量名，cpu 为 CPU 编号；地址由变量基址加上该 CPU
 * 的偏移得到。
 */
#define per_cpu(var, cpu)    (*RELOC_HIDE(&per_cpu_##var, __per_cpu_offset[(cpu)]))

#else

/**
 * @brief 访问当前 CPU 的 Per-CPU 变量（UP 模式）
 *
 * UP 模式下直接访问静态变量，var 为 Per-CPU 变量名。
 */
#define this_cpu(var)     per_cpu_##var

/**
 * @brief 访问指定 CPU 的 Per-CPU 变量（UP 模式）
 *
 * UP 模式下只有一个 CPU，cpu 参数被忽略，直接访问静态变量。
 */
#define per_cpu(var, cpu) per_cpu_##var

#endif

/** @brief 获取当前 CPU 的 Per-CPU 变量（与 this_cpu() 等价） */
#define get_cpu_var(var) this_cpu(var)

/** @brief 释放 Per-CPU 变量访问（空操作，仅用于接口对称） */
#define put_cpu_var(var)

/**
 * @brief 获取当前 CPU 的 Per-CPU 数据区偏移
 *
 * @return Per-CPU 数据区相对基准地址的字节偏移
 *
 * @note 当前代码树中仅保留该函数声明，未找到对应实现。
 */
virtual_addr_t vmm_per_cpu_current_offset(void);

/**
 * @brief 初始化 Per-CPU 数据区
 *
 * @return 成功返回 VMM_OK；SMP 模式下内存分配失败返回 VMM_ERR_NOMEM
 *
 * @details SMP 模式下为每个可能的 CPU 分配页对齐的数据区并计算
 *          __per_cpu_offset；UP 模式下无需处理，直接返回 VMM_OK。
 */
int vmm_per_cpu_init(void);

#endif /* __VMM_PERCPU_H__ */
