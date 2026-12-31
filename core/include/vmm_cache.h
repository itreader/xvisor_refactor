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
 * @file vmm_cache.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 缓存维护操作的统一接口
 *
 * @details 导出体系结构提供的缓存行大小，并把整缓存、地址范围、页面的
 *          刷新/无效化/写回操作封装为 vmm_* 宏。若体系结构未实现某个
 *          操作（未定义对应的 ARCH_HAS_* 宏），相应宏展开为空操作。
 */

#ifndef __VMM_CACHE_H__
#define __VMM_CACHE_H__

#include <arch_cache.h>
#include <vmm_macros.h>
#include <vmm_types.h>

/* 体系结构必须提供缓存行大小及其以 2 为底的对数，否则编译报错 */
#ifndef ARCH_CACHE_LINE_SIZE
#error "Architecture support must provide ARCH_CACHE_LINE_SIZE."
#endif

#ifndef ARCH_CACHE_LINE_SHIFT
#error "Architecture support must provide ARCH_CACHE_LINE_SHIFT."
#endif

/** @brief 缓存行大小（字节） */
#define VMM_CACHE_LINE_SIZE  ARCH_CACHE_LINE_SIZE
/** @brief 缓存行大小的以 2 为底的对数 */
#define VMM_CACHE_LINE_SHIFT ARCH_CACHE_LINE_SHIFT

/**
 * @brief 把 x 向上对齐到缓存行大小
 *
 * @param x 待对齐的值
 * @return 对齐后的值
 *
 * 平台可预先定义同名宏以覆盖默认实现。
 */
#ifndef VMM_CACHE_ALIGN
#define VMM_CACHE_ALIGN(x) align(x, VMM_CACHE_LINE_SIZE)
#endif

/**
 * @brief 将变量按缓存行大小对齐
 *
 * 平台可预先定义同名宏以覆盖默认实现。
 */
#ifndef __cacheline_aligned
#define __cacheline_aligned __attribute__((aligned(VMM_CACHE_LINE_SIZE)))
#endif

/**
 * @brief SMP 下将变量按缓存行大小对齐
 *
 * 当前实现不区分 SMP 配置，与 __cacheline_aligned 相同；平台可预先
 * 定义同名宏以覆盖。
 */
#ifndef __cacheline_aligned_in_smp
#define __cacheline_aligned_in_smp __attribute__((aligned(VMM_CACHE_LINE_SIZE)))
#endif

/**
 * @brief 刷新全部缓存
 *
 * 体系结构定义 ARCH_HAS_FLUSH_CACHE_ALL 时调用 arch_flush_cache_all()，
 * 否则为空操作。
 */
#ifndef ARCH_HAS_FLUSH_CACHE_ALL
#define vmm_flush_cache_all()                                                                                                                        \
    do {                                                                                                                                             \
    } while (0)
#else
#define vmm_flush_cache_all() arch_flush_cache_all()
#endif

/**
 * @brief 刷新给定地址范围内的缓存
 *
 * @param start 起始虚拟地址
 * @param end 结束虚拟地址
 *
 * 体系结构定义 ARCH_HAS_FLUSH_CACHE_RANGE 时调用
 * arch_flush_cache_range()，否则为空操作。
 */
#ifndef ARCH_HAS_FLUSH_CACHE_RANGE
#define vmm_flush_cache_range(start, end)                                                                                                            \
    do {                                                                                                                                             \
    } while (0)
#else
#define vmm_flush_cache_range(start, end) arch_flush_cache_range(start, end)
#endif

/**
 * @brief 刷新指定页面的缓存
 *
 * @param page_va 页面的虚拟地址
 *
 * 体系结构定义 ARCH_HAS_FLUSH_CACHE_PAGE 时调用
 * arch_flush_cache_page()，否则为空操作。
 */
#ifndef ARCH_HAS_FLUSH_CACHE_PAGE
#define vmm_flush_cache_page(page_va)                                                                                                                \
    do {                                                                                                                                             \
    } while (0)
#else
#define vmm_flush_cache_page(page_va) arch_flush_cache_page(page_va)
#endif

/**
 * @brief 刷新给定地址范围内的指令缓存
 *
 * @param start 起始虚拟地址
 * @param end 结束虚拟地址
 *
 * 体系结构定义 ARCH_HAS_FLUSH_ICACHE_RANGE 时调用
 * arch_flush_icache_range()，否则为空操作。
 */
#ifndef ARCH_HAS_FLUSH_ICACHE_RANGE
#define vmm_flush_icache_range(start, end)                                                                                                           \
    do {                                                                                                                                             \
    } while (0)
#else
#define vmm_flush_icache_range(start, end) arch_flush_icache_range(start, end)
#endif

/**
 * @brief 刷新指定页面的指令缓存
 *
 * @param page_va 页面的虚拟地址
 *
 * 体系结构定义 ARCH_HAS_FLUSH_ICACHE_PAGE 时调用
 * arch_flush_icache_page()，否则为空操作。
 */
#ifndef ARCH_HAS_FLUSH_ICACHE_PAGE
#define vmm_flush_icache_page(page_va)                                                                                                               \
    do {                                                                                                                                             \
    } while (0)
#else
#define vmm_flush_icache_page(page_va) arch_flush_icache_page(page_va)
#endif

/**
 * @brief 刷新给定地址范围内的数据缓存
 *
 * @param start 起始虚拟地址
 * @param end 结束虚拟地址
 *
 * 刷新通常包含写回（clean）和无效化（invalidate）两个动作。体系结构
 * 定义 ARCH_HAS_FLUSH_DCACHE_RANGE 时调用 arch_flush_dcache_range()，
 * 否则为空操作。
 */
#ifndef ARCH_HAS_FLUSH_DCACHE_RANGE
#define vmm_flush_dcache_range(start, end)                                                                                                           \
    do {                                                                                                                                             \
    } while (0)
#else
#define vmm_flush_dcache_range(start, end) arch_flush_dcache_range(start, end)
#endif

/**
 * @brief 刷新指定页面的数据缓存
 *
 * @param page_va 页面的虚拟地址
 *
 * 体系结构定义 ARCH_HAS_FLUSH_DCACHE_PAGE 时调用
 * arch_flush_dcache_page()，否则为空操作。
 */
#ifndef ARCH_HAS_FLUSH_DCACHE_PAGE
#define vmm_flush_dcache_page(page_va)                                                                                                               \
    do {                                                                                                                                             \
    } while (0)
#else
#define vmm_flush_dcache_page(page_va) arch_flush_dcache_page(page_va)
#endif

/**
 * @brief 无效化给定地址范围内的数据缓存
 *
 * @param start 起始虚拟地址
 * @param end 结束虚拟地址
 *
 * 体系结构定义 ARCH_HAS_INV_DCACHE_RANGE 时调用
 * arch_inv_dcache_range()，否则为空操作。
 */
#ifndef ARCH_HAS_INV_DCACHE_RANGE
#define vmm_inv_dcache_range(start, end)                                                                                                             \
    do {                                                                                                                                             \
    } while (0)
#else
#define vmm_inv_dcache_range(start, end) arch_inv_dcache_range(start, end)
#endif

/**
 * @brief 写回（clean）给定地址范围内的数据缓存
 *
 * @param start 起始虚拟地址
 * @param end 结束虚拟地址
 *
 * 体系结构定义 ARCH_HAS_CLEAN_DCACHE_RANGE 时调用
 * arch_clean_dcache_range()，否则为空操作。
 */
#ifndef ARCH_HAS_CLEAN_DCACHE_RANGE
#define vmm_clean_dcache_range(start, end)                                                                                                           \
    do {                                                                                                                                             \
    } while (0)
#else
#define vmm_clean_dcache_range(start, end) arch_clean_dcache_range(start, end)
#endif

/**
 * @brief 外层缓存（如 L2）范围操作
 *
 * @param start 起始虚拟地址
 * @param end 结束虚拟地址
 *
 * 未定义 ARCH_HAS_OUTERCACHE 时，vmm_inv_outer_cache_range()、
 * vmm_clean_outer_cache_range() 和 vmm_flush_outer_cache_range() 均为
 * 空操作。定义该宏时：无效化调用 arch_inv_outer_cache_range()；
 * 写回操作当前也调用 arch_inv_outer_cache_range()（与“写回”语义不一致）；
 * 刷新调用 arch_flush_outer_cache_range()。
 */
#ifndef ARCH_HAS_OUTERCACHE
#define vmm_inv_outer_cache_range(start, end)                                                                                                        \
    do {                                                                                                                                             \
    } while (0)
#define vmm_clean_outer_cache_range(start, end)                                                                                                      \
    do {                                                                                                                                             \
    } while (0)
#define vmm_flush_outer_cache_range(start, end)                                                                                                      \
    do {                                                                                                                                             \
    } while (0)
#else
#define vmm_inv_outer_cache_range(start, end)   arch_inv_outer_cache_range(start, end)
#define vmm_clean_outer_cache_range(start, end) arch_inv_outer_cache_range(start, end)
#define vmm_flush_outer_cache_range(start, end) arch_flush_outer_cache_range(start, end)
#endif

#endif /* __VMM_CACHE_H__ */
