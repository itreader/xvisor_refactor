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
 * @file arch_cache.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 体系结构相关的缓存操作
 */
#ifndef _ARCH_CACHE_H__
#define _ARCH_CACHE_H__

/** @brief 缓存行大小（字节） */
#define ARCH_CACHE_LINE_SIZE  64
/** @brief 缓存行大小的对数（2^6 = 64） */
#define ARCH_CACHE_LINE_SHIFT 6

/* 原型：
 * void arch_flush_cache_all(void)
 */
/** @brief 当前体系结构未提供整体刷新缓存（flush all）的实现 */
#undef ARCH_HAS_FLUSH_CACHE_ALL

/* 原型：
 * void arch_flush_cache_range(virtual_addr_t start, virtual_addr_t end)
 */
/** @brief 当前体系结构未提供按地址范围刷新缓存的实现 */
#undef ARCH_HAS_FLUSH_CACHE_RANGE

/* 原型：
 * void arch_flush_dcache_range(virtual_addr_t start, virtual_addr_t end)
 */
/** @brief 当前体系结构未提供按地址范围刷新数据缓存的实现 */
#undef ARCH_HAS_FLUSH_DCACHE_RANGE

/* 原型：
 * void arch_inv_cache_range(virtual_addr_t start, virtual_addr_t end)
 */
/** @brief 当前体系结构未提供按地址范围无效化数据缓存的实现 */
#undef ARCH_HAS_INV_DCACHE_RANGE

/* 原型：
 * void arch_clean_cache_range(virtual_addr_t start, virtual_addr_t end)
 */
/** @brief 当前体系结构未提供按地址范围写回（clean）数据缓存的实现 */
#undef ARCH_HAS_CLEAN_DCACHE_RANGE

/** @brief 当前体系结构未提供预取（prefetch）实现 */
#undef ARCH_HAS_PREFETCH

#endif /* _ARCH_CACHE_H__ */
