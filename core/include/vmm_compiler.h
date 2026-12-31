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
 * @file vmm_compiler.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 编译器相关的属性与辅助宏
 *
 * @details 集中定义 GCC 函数/变量属性、段放置属性、字符串化、编译器屏障
 *          和分支预测提示，屏蔽不同编译配置与体系结构之间的差异。
 */

#ifndef __VMM_COMPILER_H__
#define __VMM_COMPILER_H__

/** @name 字符串化与编译器屏障
 * @{
 */
/** @brief 将参数列表转换为字符串字面量，参数中的宏不会被展开 */
#define tostring(s...)  #s
/** @brief 先展开参数中的宏，再转换为字符串字面量 */
#define stringify(s...) tostring(s)
/** @brief 编译器内存屏障：阻止编译器跨越该点重排内存访问，不生成硬件指令 */
#define barrier()       __asm__ __volatile__("" : : : "memory")
/** @} */

/** @name 函数与变量属性
 * @{
 */
#define __noinline      __attribute__((noinline))               /**< 禁止函数内联 */
#define __always_inline inline __attribute__((always_inline))   /**< 强制函数内联 */
#define __unused        __attribute__((unused))                 /**< 标记可能未使用的对象，抑制编译警告 */
#define __maybe_unused  __attribute__((unused))                 /**< 同 __unused，表示对象可能未被使用 */
#define __used          __attribute__((used))                   /**< 即使未被引用也保留定义 */
#define __aligned(x)    __attribute__((aligned(x)))             /**< 按 x 字节对齐 */
#define __noreturn      __attribute__((noreturn))               /**< 标记函数不会返回 */
#define __notrace       __attribute__((no_instrument_function)) /**< 禁止对该函数插桩（profiling） */
#define __packed        __attribute__((packed))                 /**< 取消结构体/联合体的填充字节 */
#define __weak          __attribute__((weak))                   /**< 声明弱符号，可被同名强符号覆盖 */
#define __mustcheck     __attribute__((warn_unused_result))     /**< 调用者未使用返回值时产生编译告警 */
#define __printf(a, b)  __attribute__((format(printf, a, b))) /**< 声明 printf 风格格式串，a 为格式串参数序号，b 为可变参数起始序号 */
/** @} */

#if defined(WARN_DEPRECATED)
#define __deprecated __attribute__((deprecated)) /**< 标记接口已弃用，使用时产生编译告警 */
#else
#define __deprecated                             /**< 未启用 WARN_DEPRECATED 时为空标记 */
#endif

/** @name 段放置属性
 * @{
 */
#define __section(S)  __attribute__((section(#S)))  /**< 把对象放入名为 S 的段 */
#define __read_mostly __section(".readmostly.data") /**< 极少修改的数据所在的段 */
#define __lock        __section(".spinlock.text")   /**< 自旋锁相关代码所在的段 */
#define __modtbl      __section(".modtbl")          /**< 模块描述表所在的段 */
#define __nidtbl      __section(".nidtbl")          /**< 设备树节点 ID 表所在的段 */
#define __symtbl      __section(".symtbl")          /**< 导出符号表所在的段 */
#define __per_cpu     __section(".per_cpu")         /**< 每 CPU 数据所在的段 */
#define __init        __section(".init.text")       /**< 初始化代码所在的段 */
#define __initconst   __section(".init.rodata")     /**< 初始化只读数据所在的段 */
#define __initdata    __section(".init.data")       /**< 初始化数据所在的段 */
#define __exit                                      /**< 退出代码标记；当前定义为空，不产生段属性 */
/** @} */

#if defined(CONFIG_SMP)
#define __cpuinit __section(".cpuinit.text") /**< SMP 下的 CPU 初始化代码段 */
#define __cpuexit                            /**< SMP 下的 CPU 退出标记；当前定义为空 */
#else
#define __cpuinit __init                     /**< 非 SMP 下等同于 __init */
#define __cpuexit __exit                     /**< 非 SMP 下等同于 __exit */
#endif

/** @brief 提示编译器 x 通常为真，用于分支预测 */
#define likely(x)   __builtin_expect(!!(x), 1)
/** @brief 提示编译器 x 通常为假，用于分支预测 */
#define unlikely(x) __builtin_expect(!!(x), 0)

#if __GNUC__ >= 4
/** @brief 使用编译器内建的 offsetof（要求 GCC 4 及以上） */
#define __compiler_offsetof(type, member) __builtin_offsetof(type, member)
#endif

#endif /* __VMM_COMPILER_H__ */
