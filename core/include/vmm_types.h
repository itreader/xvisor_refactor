/**
 * Copyright (c) 2010 Himanshu Chauhan.
 *               2016 Open Wide
 *               2016 Institut de Recherche Technologique SystemX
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
 * @file vmm_types.h
 * @author Himanshu Chauhan (hchauhan@nulltrace.org)
 * @author Pavel Borzenkov (pavel.borzenkov@gmail.com)
 * @author Jean Guyomarc'h (jean.guyomarch@openwide.fr)
 * @brief Xvisor 通用类型与 printf 格式串
 *
 * @details 定义布尔/空指针常量、DMA 与资源管理相关类型别名，以及供
 *          vmm_printf() 等格式化函数使用的可移植整数、地址和大小格式串。
 */

#ifndef __VMM_TYPES_H__
#define __VMM_TYPES_H__

#include <arch_types.h>

/** @name 布尔与空指针常量
 * @{
 */
#define TRUE  1           /**< 逻辑真 */
#define FALSE 0           /**< 逻辑假 */
#define true  TRUE        /**< 小写真值别名 */
#define false FALSE       /**< 小写假值别名 */
#define NULL  ((void *)0) /**< 空指针常量 */
/** @} */

/** @brief DMA 地址类型，使用物理地址表示 */
typedef physical_addr_t dma_addr_t;
/** @brief 资源地址类型，使用物理地址表示 */
typedef physical_addr_t resource_addr_t;
/** @brief 资源大小类型，使用物理大小表示 */
typedef physical_size_t resource_size_t;

/* 以下宏对应 C99 <inttypes.h>/POSIX 的可移植 printf 格式串接口 */

/** @name 有符号整数的十进制格式串
 * @{
 */
#define PRId8      "d"                     /**< int8_t 的十进制格式 */
#define PRId16     "d"                     /**< int16_t 的十进制格式 */
#define PRId32     "d"                     /**< int32_t 的十进制格式 */
#define PRId64     __ARCH_PRI64_PREFIX "d" /**< int64_t 的十进制格式 */
#define PRIi8      "i"                     /**< int8_t 的十进制格式（i 与 d 等价） */
#define PRIi16     "i"                     /**< int16_t 的十进制格式（i 与 d 等价） */
#define PRIi32     "i"                     /**< int32_t 的十进制格式（i 与 d 等价） */
#define PRIi64     __ARCH_PRI64_PREFIX "i" /**< int64_t 的十进制格式（i 与 d 等价） */
/** @} */

/** @name 无符号整数的十进制格式串
 * @{
 */
#define PRIu8      "u"                     /**< uint8_t 的十进制格式 */
#define PRIu16     "u"                     /**< uint16_t 的十进制格式 */
#define PRIu32     "u"                     /**< uint32_t 的十进制格式 */
#define PRIu64     __ARCH_PRI64_PREFIX "u" /**< uint64_t 的十进制格式 */
/** @} */

/** @name 小写十六进制格式串
 * @{
 */
#define PRIx8      "x"                     /**< uint8_t 的小写十六进制格式 */
#define PRIx16     "x"                     /**< uint16_t 的小写十六进制格式 */
#define PRIx32     "x"                     /**< uint32_t 的小写十六进制格式 */
#define PRIx64     __ARCH_PRI64_PREFIX "x" /**< uint64_t 的小写十六进制格式 */
/** @} */

/** @name 大写十六进制格式串
 * @{
 */
#define PRIX8      "X"                     /**< uint8_t 的大写十六进制格式 */
#define PRIX16     "X"                     /**< uint16_t 的大写十六进制格式 */
#define PRIX32     "X"                     /**< uint32_t 的大写十六进制格式 */
#define PRIX64     __ARCH_PRI64_PREFIX "X" /**< uint64_t 的大写十六进制格式 */
/** @} */

/** @name 非标准的地址与大小格式串
 *
 * 用于打印地址及其大小，避免为不同体系结构编写冗长的条件编译代码；
 * 实际宽度由 arch_types.h 提供的 __ARCH_PRI* 前缀和位数决定。
 * @{
 */
#define PRIADDR    "0" __ARCH_PRIADDR_DIGITS __ARCH_PRIADDR_PREFIX "X"   /**< virtual_addr_t 的十六进制格式 */
#define PRIADDR64  "016" __ARCH_PRI64_PREFIX "X"                         /**< 固定 16 位十六进制宽度的 64 位数值格式 */
#define PRISIZE    __ARCH_PRISIZE_PREFIX "u"                             /**< virtual_size_t/size_t 的十进制无符号格式 */

#define PRIPADDR   "0" __ARCH_PRIPADDR_DIGITS __ARCH_PRIPADDR_PREFIX "X" /**< physical_addr_t 的十六进制格式 */
#define PRIPADDR64 "016" __ARCH_PRI64_PREFIX "X"                         /**< 固定 16 位十六进制宽度的 64 位物理数值格式 */
#define PRIPSIZE   __ARCH_PRIPSIZE_PREFIX "u"                            /**< physical_size_t 的十进制无符号格式 */
/** @} */

#endif /* __VMM_TYPES_H__ */
