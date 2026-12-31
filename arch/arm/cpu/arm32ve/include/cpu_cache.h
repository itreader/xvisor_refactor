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
 * @file cpu_cache.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief cache interface of a ARM processor
 */
#ifndef __CPU_CACHE_H__
#define __CPU_CACHE_H__

#include <vmm_types.h>

/** Invalidate all instruction caches */
void invalidate_icache(void);

/**
 * @brief 按 MVA 失效指令缓存
 *
 * @details ARMv7 无按 MVA 失效指令缓存行的操作，实现为失效整个
 *          指令缓存到 PoU。
 *
 * @param mva 目标内存虚拟地址（实现中未使用）
 */
void invalidate_icache_mva(virtual_addr_t mva);

/**
 * @brief 按 set/way 失效指令缓存
 *
 * @details 无对应的 set/way 指令缓存操作，实现为失效整个指令缓存。
 *
 * @param line set/way 编码值（实现中未使用）
 */
void invalidate_icache_line(uint32_t line);

/** Invalidate entire branch predictor array */
void invalidate_bpredictor(void);

/**
 * @brief 按 MVA 失效分支预测器项
 *
 * @details 当前实现执行的是失效整个分支预测器的操作。
 *
 * @param mva 目标内存虚拟地址（实现中未使用）
 */
void invalidate_bpredictor_mva(virtual_addr_t mva);

/** Invalidate data caches */
void invalidate_dcache(void);

/**
 * @brief 按 MVA 失效数据缓存行
 *
 * @param mva 目标内存虚拟地址
 */
void invalidate_dcache_mva(virtual_addr_t mva);

/**
 * @brief 按 MVA 范围失效数据缓存行
 *
 * @details 范围两端先对齐到缓存行大小；未对齐的首/尾行会先
 *          做“清回+失效”以避免丢失邻行脏数据。
 *
 * @param start 区域起始虚拟地址
 * @param end 区域结束虚拟地址
 */
void invalidate_dcache_mva_range(virtual_addr_t start, virtual_addr_t end);

/**
 * @brief 按 set/way 失效数据缓存行
 *
 * @param line set/way 编码值（Way 与 Set 的组合）
 */
void invalidate_dcache_line(uint32_t line);

/** Invalidate unified (instruction or data) cache */
void invalidate_idcache(void);

/**
 * @brief 按 MVA 失效统一缓存（指令与数据）
 *
 * @details 依次失效指令缓存与数据缓存的对应行。
 *
 * @param mva 目标内存虚拟地址
 */
void invalidate_idcache_mva(virtual_addr_t mva);

/**
 * @brief 按 set/way 失效统一缓存（指令与数据）
 *
 * @details 指令缓存部分实现为整体失效，数据缓存按 set/way 失效。
 *
 * @param line set/way 编码值（Way 与 Set 的组合）
 */
void invalidate_idcache_line(uint32_t line);

/** Clean data cache */
void clean_dcache(void);

/**
 * @brief 按 MVA 清回数据缓存行
 *
 * @param mva 目标内存虚拟地址
 */
void clean_dcache_mva(virtual_addr_t mva);

/**
 * @brief 按 MVA 范围清回数据缓存行
 *
 * @details 起始地址对齐到缓存行后逐行清回直至 end。
 *
 * @param start 区域起始虚拟地址
 * @param end 区域结束虚拟地址
 */
void clean_dcache_mva_range(virtual_addr_t start, virtual_addr_t end);

/**
 * @brief 按 set/way 清回数据缓存行
 *
 * @param line set/way 编码值（Way 与 Set 的组合）
 */
void clean_dcache_line(uint32_t line);

/** Clean unified (instruction or data) cache */
void clean_idcache(void);

/**
 * @brief 按 MVA 清回统一缓存（指令与数据）
 *
 * @details 指令缓存无清回操作，实现仅清回数据缓存。
 *
 * @param mva 目标内存虚拟地址
 */
void clean_idcache_mva(virtual_addr_t mva);

/**
 * @brief 按 set/way 清回统一缓存（指令与数据）
 *
 * @details 指令缓存无清回操作，实现仅按 set/way 清回数据缓存。
 *
 * @param line set/way 编码值（Way 与 Set 的组合）
 */
void clean_idcache_line(uint32_t line);

/** Clean and invalidate data cache */
void clean_invalidate_dcache(void);

/**
 * @brief 按 MVA 清回并失效数据缓存行
 *
 * @param mva 目标内存虚拟地址
 */
void clean_invalidate_dcache_mva(virtual_addr_t mva);

/**
 * @brief 按 MVA 范围清回并失效数据缓存行
 *
 * @details 起始地址对齐到缓存行后逐行清回并失效直至 end。
 *
 * @param start 区域起始虚拟地址
 * @param end 区域结束虚拟地址
 */
void clean_invalidate_dcache_mva_range(virtual_addr_t start, virtual_addr_t end);

/**
 * @brief 按 set/way 清回并失效数据缓存行
 *
 * @param line set/way 编码值（Way 与 Set 的组合）
 */
void clean_invalidate_dcache_line(uint32_t line);

/** Clean and invalidate unified (instruction or data) cache */
void clean_invalidate_idcache(void);

/**
 * @brief 按 MVA 清回并失效统一缓存（指令与数据）
 *
 * @details 指令缓存部分实现为整体失效，数据缓存按 MVA 清回并失效。
 *
 * @param mva 目标内存虚拟地址
 */
void clean_invalidate_idcache_mva(virtual_addr_t mva);

/**
 * @brief 按 set/way 清回并失效统一缓存（指令与数据）
 *
 * @details 指令缓存部分实现为整体失效，数据缓存按 set/way 清回并失效。
 *
 * @param line set/way 编码值（Way 与 Set 的组合）
 */
void clean_invalidate_idcache_line(uint32_t line);

#endif /* __CPU_CACHE_H__ */
