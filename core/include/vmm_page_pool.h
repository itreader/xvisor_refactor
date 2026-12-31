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
 * @file vmm_page_pool.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 页池子系统接口
 *
 * @details 页池以主机大页为单位申请内存并跟踪页分配情况，按内存属性
 *          （普通、DMA、I/O 等）划分为多个独立页池。页池中的“页”大小
 *          为 VMM_PAGE_SIZE 字节。
 */
#ifndef _VMM_PAGE_POOL_H__
#define _VMM_PAGE_POOL_H__

#include <vmm_types.h>

/**
 * @brief 页池类型
 *
 * 每个类型对应一组独立的内存属性标志、锁和统计信息。
 */
enum vmm_page_pool_type {
    VMM_PAGE_POOL_NORMAL = 0,      /**< 普通可缓存、可缓冲内存页 */
    VMM_PAGE_POOL_NORMAL_NOCACHE,  /**< 普通不可缓存内存页 */
    VMM_PAGE_POOL_NORMAL_WT,       /**< 普通写直达（write-through）内存页 */
    VMM_PAGE_POOL_DMA_COHERENT,    /**< DMA 一致性内存页 */
    VMM_PAGE_POOL_DMA_NONCOHERENT, /**< DMA 非一致性内存页 */
    VMM_PAGE_POOL_IO,              /**< 设备 I/O 内存页 */
    VMM_PAGE_POOL_MAX              /**< 页池类型数量（哨兵值，不是有效类型） */
};

/**
 * @brief 获取页池类型的名称
 *
 * @param page_type 页池类型
 * @return 类型名称字符串；类型非法时返回 NULL
 */
const char *vmm_page_pool_name(enum vmm_page_pool_type page_type);

/**
 * @brief 获取页池当前占用的虚拟地址空间总大小
 *
 * @param page_type 页池类型
 * @return 所有页池条目的空间之和（字节）；类型非法时返回 0
 */
virtual_size_t vmm_page_pool_space(enum vmm_page_pool_type page_type);

/**
 * @brief 获取页池中页池条目的数量
 *
 * @param page_type 页池类型
 * @return 条目数量；类型非法时返回 0
 */
uint32_t vmm_page_pool_entry_count(enum vmm_page_pool_type page_type);

/**
 * @brief 获取页池当前占用的大页总数
 *
 * @param page_type 页池类型
 * @return 大页数量；类型非法时返回 0
 */
uint32_t vmm_page_pool_huge_page_count(enum vmm_page_pool_type page_type);

/**
 * @brief 获取页池管理的页帧总数（含已分配页）
 *
 * @param page_type 页池类型
 * @return 页帧数量；类型非法时返回 0
 */
uint32_t vmm_page_pool_page_count(enum vmm_page_pool_type page_type);

/**
 * @brief 获取页池中尚未分配的页帧数量
 *
 * @param page_type 页池类型
 * @return 可用页帧数量；类型非法时返回 0
 */
uint32_t vmm_page_pool_page_avail_count(enum vmm_page_pool_type page_type);

/**
 * @brief 从页池分配连续的物理页
 *
 * @param page_type 页池类型
 * @param page_count 请求的页数，必须大于 0
 * @return 分配的连续页块起始虚拟地址（按页对齐）
 *
 * @note 页面类型非法或无法获得页池条目时会触发内核 panic。
 */
virtual_addr_t vmm_page_pool_alloc(enum vmm_page_pool_type page_type, uint32_t page_count);

/**
 * @brief 将页块归还到页池
 *
 * @param page_type 页池类型
 * @param page_va 页块起始虚拟地址（先前由 vmm_page_pool_alloc 返回）
 * @param page_count 归还的页数
 * @return VMM_OK 表示成功；VMM_ERR_NOTAVAIL 表示页块不属于该页池，
 *         或该条目的已分配页数小于 page_count
 *
 * @note 页面类型非法时会触发内核 panic。
 */
int vmm_page_pool_free(enum vmm_page_pool_type page_type, virtual_addr_t page_va, uint32_t page_count);

/**
 * @brief 初始化页池子系统
 *
 * @return 始终返回 VMM_OK
 */
int vmm_page_pool_init(void);

#endif
