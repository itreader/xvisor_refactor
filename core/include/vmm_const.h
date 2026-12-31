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
 * @file vmm_const.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 汇编与 C 代码共享的常量构造宏
 *
 * @details 提供在 C 与汇编两种环境下均可使用的常量类型后缀、强制转换
 *          和位掩码构造宏，使同一份常量定义能被两种语言共同引用。
 *
 * The source has been largely adapted from Linux 4.x or higher:
 * include/uapi/linux/const.h
 *
 * The original code is licensed under the GPL.
 */
#ifndef _VMM_CONST_H__
#define _VMM_CONST_H__

/* 部分常量宏同时供汇编器和 C 代码使用，不能无条件地添加 'UL' 等类型
 * 后缀，因此用下面的宏屏蔽这种差异。同理，_AT() 在 C 中会把表达式
 * 强制转换为指定类型，而在汇编中保持原样。
 */

/** @name 汇编与 C 共享的常量构造宏
 *
 * 需要拼接类型后缀的宏（_AC/_UL/_ULL/UL/ULL）中，X 必须是单个整型字面量
 * 记号（如 100、0x10）；若传入含运算符的表达式，类型后缀会直接拼接到
 * 最后一个记号之后，产生非预期结果。
 * @{
 */
#ifdef __ASSEMBLY__
#define _AC(X, Y) X                 /**< 汇编环境：直接展开为 X，忽略类型后缀 Y */
#define _AT(T, X) X                 /**< 汇编环境：不做类型转换，直接展开为 X */
#else
#define __AC(X, Y) (X##Y)           /**< C 环境：把类型后缀 Y 拼接到 X 之后 */
#define _AC(X, Y)  __AC(X, Y)       /**< C 环境：为常量 X 拼接类型后缀 Y */
#define _AT(T, X)  ((T)(X))         /**< C 环境：把 X 强制转换为类型 T */
#endif

#define _UL(x)     (_AC(x, UL))     /**< 为常量 x 添加 UL 后缀（汇编中忽略后缀） */
#define _ULL(x)    (_AC(x, ULL))    /**< 为常量 x 添加 ULL 后缀（汇编中忽略后缀） */

#define _BITUL(x)  (_UL(1) << (x))  /**< 构造第 x 位掩码（C 中为 unsigned long） */
#define _BITULL(x) (_ULL(1) << (x)) /**< 构造第 x 位掩码（C 中为 unsigned long long） */

#define UL(x)      (_UL(x))         /**< 生成带 UL 后缀的常量表达式（汇编中保持常量） */
#define ULL(x)     (_ULL(x))        /**< 生成带 ULL 后缀的常量表达式（汇编中保持常量） */
/** @} */

#endif
