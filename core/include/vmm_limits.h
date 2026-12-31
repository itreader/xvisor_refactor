/**
 * Copyright (c) 2013 Jean-Christophe Dubois.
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
 * @file vmm_limits.h
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief Xvisor 通用限制与常量定义
 *
 * @details 汇总标准整型与定宽整型的极值、常用 2 的幂大小、时间单位
 *          换算常量，以及设备/模块名称等字段的缓冲区长度。
 */

#ifndef __VMM_LIMITS_H__
#define __VMM_LIMITS_H__

#include <vmm_types.h>

/** @name 标准整型极值
 * @{
 */
#define USHRT_MAX                 ((uint16_t)(~0U))           /**< unsigned short 最大值 */
#define SHRT_MAX                  ((int16_t)(USHRT_MAX >> 1)) /**< short 最大值 */
#define SHRT_MIN                  ((int16_t)(-SHRT_MAX - 1))  /**< short 最小值 */
#define INT_MAX                   ((int)(~0U >> 1))           /**< int 最大值 */
#define INT_MIN                   (-INT_MAX - 1)              /**< int 最小值 */
#define UINT_MAX                  (~0U)                       /**< unsigned int 最大值 */
#define LONG_MAX                  ((long)(~0UL >> 1))         /**< long 最大值 */
#define LONG_MIN                  (-LONG_MAX - 1)             /**< long 最小值 */
#define ULONG_MAX                 (~0UL)                      /**< unsigned long 最大值 */
#define LLONG_MAX                 ((long long)(~0ULL >> 1))   /**< long long 最大值 */
#define LLONG_MIN                 (-LLONG_MAX - 1)            /**< long long 最小值 */
#define ULLONG_MAX                (~0ULL)                     /**< unsigned long long 最大值 */
#define SIZE_MAX                  (~(size_t)0)                /**< size_t 最大值 */
/** @} */

/** @name 定宽整型极值
 * @{
 */
#define U8_MAX                    ((uint8_t)~0U)            /**< uint8_t 最大值 */
#define S8_MAX                    ((int8_t)(U8_MAX >> 1))   /**< int8_t 最大值 */
#define S8_MIN                    ((int8_t)(-S8_MAX - 1))   /**< int8_t 最小值 */
#define U16_MAX                   ((uint16_t)~0U)           /**< uint16_t 最大值 */
#define S16_MAX                   ((int16_t)(U16_MAX >> 1)) /**< int16_t 最大值 */
#define S16_MIN                   ((int16_t)(-S16_MAX - 1)) /**< int16_t 最小值 */
#define U32_MAX                   ((uint32_t)~0U)           /**< uint32_t 最大值 */
#define S32_MAX                   ((int32_t)(U32_MAX >> 1)) /**< int32_t 最大值 */
#define S32_MIN                   ((int32_t)(-S32_MAX - 1)) /**< int32_t 最小值 */
#define U64_MAX                   ((uint64_t)~0ULL)         /**< uint64_t 最大值 */
#define S64_MAX                   ((int64_t)(U64_MAX >> 1)) /**< int64_t 最大值 */
#define S64_MIN                   ((int64_t)(-S64_MAX - 1)) /**< int64_t 最小值 */
/** @} */

/** @name 以 2 的幂表示的大小常量（单位：字节）
 *
 * SZ_n 表示 n 字节；SZ_nK、SZ_nM、SZ_nG 分别表示 n KiB、MiB、GiB，
 * 即 K/M/G 均按 1024 进制换算。
 * @{
 */
#define SZ_1                      0x00000001
#define SZ_2                      0x00000002
#define SZ_4                      0x00000004
#define SZ_8                      0x00000008
#define SZ_16                     0x00000010
#define SZ_32                     0x00000020
#define SZ_64                     0x00000040
#define SZ_128                    0x00000080
#define SZ_256                    0x00000100
#define SZ_512                    0x00000200

#define SZ_1K                     0x00000400
#define SZ_2K                     0x00000800
#define SZ_4K                     0x00001000
#define SZ_8K                     0x00002000
#define SZ_16K                    0x00004000
#define SZ_32K                    0x00008000
#define SZ_64K                    0x00010000
#define SZ_128K                   0x00020000
#define SZ_256K                   0x00040000
#define SZ_512K                   0x00080000

#define SZ_1M                     0x00100000
#define SZ_2M                     0x00200000
#define SZ_4M                     0x00400000
#define SZ_8M                     0x00800000
#define SZ_16M                    0x01000000
#define SZ_32M                    0x02000000
#define SZ_64M                    0x04000000
#define SZ_128M                   0x08000000
#define SZ_256M                   0x10000000
#define SZ_512M                   0x20000000

#define SZ_1G                     0x40000000
#define SZ_2G                     0x80000000
/** @} */

/** @name 时间单位换算常量
 * @{
 */
#define MSEC_PER_SEC              1000L              /**< 每秒毫秒数 */
#define USEC_PER_MSEC             1000L              /**< 每毫秒微秒数 */
#define NSEC_PER_USEC             1000L              /**< 每微秒纳秒数 */
#define NSEC_PER_MSEC             1000000L           /**< 每毫秒纳秒数 */
#define USEC_PER_SEC              1000000L           /**< 每秒微秒数 */
#define NSEC_PER_SEC              1000000000L        /**< 每秒纳秒数 */
#define FSEC_PER_SEC              1000000000000000LL /**< 每秒飞秒数 */
/** @} */

/** @name 元信息字段的缓冲区长度（字节）
 * @{
 */
#define VMM_FIELD_LICENSE_SIZE    32  /**< 许可证标识缓冲区长度 */
#define VMM_FIELD_AUTHOR_SIZE     32  /**< 作者缓冲区长度 */
#define VMM_FIELD_TYPE_SIZE       32  /**< 类型缓冲区长度 */
#define VMM_FIELD_SHORT_NAME_SIZE 32  /**< 短名称缓冲区长度 */
#define VMM_FIELD_NAME_SIZE       64  /**< 名称缓冲区长度 */
#define VMM_FIELD_DESC_SIZE       128 /**< 描述缓冲区长度 */
#define VMM_FIELD_COMPAT_SIZE     128 /**< 兼容性（compatible）字符串缓冲区长度 */
/** @} */

#endif /* __VMM_LIMITS_H__ */
