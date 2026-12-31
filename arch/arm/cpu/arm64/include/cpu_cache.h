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
 * @file cpu_cache.h
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief cache interface of a ARM processor
 */
#ifndef __CPU_CACHE_H__
#define __CPU_CACHE_H__

#include <vmm_types.h>

/** Invalidate all instruction caches */
void invalidate_icache(void);

/**
 * @brief 按 MVA 使指令缓存行失效（到 PoU）
 *
 * @param mva 待失效指令缓存行的虚拟地址
 */
void invalidate_icache_mva(virtual_addr_t mva);

/**
 * @brief 按 MVA 使数据缓存行失效（到 PoC）
 *
 * @param mva 待失效数据缓存行的虚拟地址
 */
void invalidate_dcache_mva(virtual_addr_t mva);

/**
 * @brief 按 MVA 地址区间使数据缓存行失效
 *
 * @param start 区间起始虚拟地址（向下对齐到缓存行边界）
 * @param end 区间结束虚拟地址（对齐后按行遍历至该地址为止，不含该地址本身）
 */
void invalidate_dcache_mva_range(virtual_addr_t start, virtual_addr_t end);

/** Clean data cache */
void clean_dcache(void);

/**
 * @brief 按 MVA 清理数据缓存行（写回到 PoC）
 *
 * @param mva 待清理数据缓存行的虚拟地址
 */
void clean_dcache_mva(virtual_addr_t mva);

/**
 * @brief 按 MVA 地址区间清理数据缓存行
 *
 * @param start 区间起始虚拟地址（向下对齐到缓存行边界）
 * @param end 区间结束虚拟地址（对齐后按行遍历至该地址为止，不含该地址本身）
 */
void clean_dcache_mva_range(virtual_addr_t start, virtual_addr_t end);

/**
 * @brief 按 set/way 清理数据缓存行
 *
 * @param line 缓存行标识（接口按 set/way 定义；arm64 实现将其作为 dc cvac 的地址操作数使用）
 */
void clean_dcache_line(uint32_t line);

/** Clean unified (instruction or data) cache */
void clean_idcache(void);

/**
 * @brief 按 MVA 清理统一（指令或数据）缓存行
 *
 * @param mva 待清理缓存行的虚拟地址
 */
void clean_idcache_mva(virtual_addr_t mva);

/**
 * @brief 按 set/way 清理统一（指令或数据）缓存行
 *
 * @param line 缓存行标识（接口按 set/way 定义；arm64 实现将其作为 dc cvac 的地址操作数使用）
 */
void clean_idcache_line(uint32_t line);

/** Clean and invalidate data cache */
void clean_invalidate_dcache(void);

/**
 * @brief 按 MVA 清理并使数据缓存行失效
 *
 * @param mva 待操作的虚拟地址
 */
void clean_invalidate_dcache_mva(virtual_addr_t mva);

/**
 * @brief 按 MVA 地址区间清理并使数据缓存行失效
 *
 * @param start 区间起始虚拟地址（向下对齐到缓存行边界）
 * @param end 区间结束虚拟地址（对齐后按行遍历至该地址为止，不含该地址本身）
 */
void clean_invalidate_dcache_mva_range(virtual_addr_t start, virtual_addr_t end);

/**
 * @brief 按 set/way 清理并使数据缓存行失效
 *
 * @param line 缓存行标识（接口按 set/way 定义；arm64 实现将其作为 dc civac 的地址操作数使用）
 */
void clean_invalidate_dcache_line(uint32_t line);

/** Clean and invalidate unified (instruction or data) cache */
void clean_invalidate_idcache(void);

/**
 * @brief 按 MVA 清理并使统一（指令或数据）缓存行失效
 *
 * @param mva 待操作的虚拟地址
 */
void clean_invalidate_idcache_mva(virtual_addr_t mva);

/**
 * @brief 按 set/way 清理并使统一（指令或数据）缓存行失效
 *
 * @param line 缓存行标识（接口按 set/way 定义；arm64 实现先整体失效指令缓存，再将其作为 dc civac 的地址操作数清理数据缓存）
 */
void clean_invalidate_idcache_line(uint32_t line);

#endif /* __CPU_CACHE_H__ */
