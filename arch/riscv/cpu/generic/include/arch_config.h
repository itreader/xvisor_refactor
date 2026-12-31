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
 * @file arch_config.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 用于声明体系结构相关可选特性的配置文件
 *
 * @details 通用代码通过本文件中定义的 ARCH_HAS_xxx 宏判断当前体系结构
 * 是否提供了某一类可选实现，从而决定是使用体系结构专用版本还是通用回退版本。
 */
#ifndef _ARCH_CONFIG_H__
#define _ARCH_CONFIG_H__

/** @brief 当前体系结构可直接读写主机物理内存，无需临时映射窗口 */
#define ARCH_HAS_MEMORY_READWRITE
/** @brief 当前体系结构支持除法运算，可使用硬件除法指令 */
#define ARCH_HAS_DIVISON_OPERATION

/** @brief 当前体系结构未提供专用 memcpy 实现，使用通用版本 */
#undef ARCH_HAS_MEMCPY
/** @brief 当前体系结构未提供专用 memset 实现，使用通用版本 */
#undef ARCH_HAS_MEMSET

#endif /* _ARCH_CONFIG_H__ */
