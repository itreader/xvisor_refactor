/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file mempool.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 固定大小实体内存池实现
 *
 * @details 内存池把一段连续内存按固定 entity_size 切成等长实体，实体
 *          首地址全部放入一个 FIFO 作为空闲表：分配即出队，释放即入队，
 *          因此分配与释放都是 O(1)，且不会产生碎片。按底层内存来源分为
 *          三种：RAW（由物理地址映射而来）、RAM（来自页池）、HEAP（一次性
 *          从内核堆申请）。池本身不做并发保护，由调用者负责同步。
 */

#include <libs/mathlib.h>
#include <libs/mempool.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>

/**
 * @brief 基于一段物理内存创建内存池
 *
 * @details 实体大小固定，池容量为 size / entity_size 个实体（向下取整，
 *          余数浪费）。先用 vmm_host_memory_map 把 [phys, phys + size)
 *          映射到内核虚拟地址空间，再用 FIFO 保存所有空闲实体的起始
 *          地址；分配即从 FIFO 取出一个地址，释放即放回。
 *
 * @param[in] entity_size  单个实体字节数，必须非 0 且不大于 size
 * @param[in] phys         物理起始地址
 * @param[in] size         内存区字节数
 * @param[in] memory_flags 映射属性标志，交给 vmm_host_memory_map
 *
 * @return 成功返回内存池指针；参数非法、描述符/ FIFO 分配失败或映射失败
 *         返回 NULL
 */
struct mempool *mempool_raw_create(uint32_t entity_size, physical_addr_t phys, virtual_size_t size, uint32_t memory_flags)
{
    uint32_t        e;
    virtual_addr_t  va;
    struct mempool *mp;

    if (!entity_size || (size < entity_size)) {
        return NULL;
    }

    mp = vmm_zalloc(sizeof(struct mempool));

    if (!mp) {
        return NULL;
    }

    mp->type         = MEMPOOL_TYPE_RAW;
    mp->entity_size  = entity_size;
    mp->entity_count = udiv64(size, entity_size);

    mp->f            = fifo_alloc(sizeof(virtual_addr_t), mp->entity_count);

    if (!mp->f) {
        vmm_free(mp);
        return NULL;
    }

    mp->entity_base = vmm_host_memory_map(phys, size, memory_flags);

    if (!mp->entity_base) {
        fifo_free(mp->f);
        vmm_free(mp);
        return NULL;
    }

    mp->d.raw.phys         = phys;
    mp->d.raw.size         = size;
    mp->d.raw.memory_flags = memory_flags;

    for (e = 0; e < mp->entity_count; e++) {
        va = mp->entity_base + e * entity_size;
        fifo_enqueue(mp->f, &va, FALSE);
    }

    return mp;
}

/**
 * @brief 用页池中的若干页创建内存池
 *
 * @details 池容量为 (VMM_PAGE_SIZE × page_count) / entity_size 个实体
 *          （向下取整），整段内存必须能容纳至少一个实体。实体地址同样
 *          通过 FIFO 管理。
 *
 * @param[in] entity_size 单个实体字节数，必须非 0 且不超过总页容量
 * @param[in] page_count  申请的页数
 * @param[in] page_type   页池类型（如普通页、DMA 页等）
 *
 * @return 成功返回内存池指针；参数非法或内存不足返回 NULL
 *
 * @note VMM_PAGE_SIZE * page_count 以 uint32_t 计算，页数很大时乘积会
 *       溢出，导致校验与实体个数都基于错误的总容量。属代码现状，本批仅登记不改。
 */
struct mempool *mempool_ram_create(uint32_t entity_size, uint32_t page_count, enum vmm_page_pool_type page_type)
{
    uint32_t        e;
    virtual_addr_t  va;
    struct mempool *mp;

    if (!entity_size || ((VMM_PAGE_SIZE * page_count) < entity_size)) {
        return NULL;
    }

    mp = vmm_zalloc(sizeof(struct mempool));

    if (!mp) {
        return NULL;
    }

    mp->type         = MEMPOOL_TYPE_RAM;
    mp->entity_size  = entity_size;
    mp->entity_count = udiv64((VMM_PAGE_SIZE * page_count), entity_size);

    mp->f            = fifo_alloc(sizeof(virtual_addr_t), mp->entity_count);

    if (!mp->f) {
        vmm_free(mp);
        return NULL;
    }

    mp->entity_base = vmm_page_pool_alloc(page_type, page_count);

    if (!mp->entity_base) {
        fifo_free(mp->f);
        vmm_free(mp);
        return NULL;
    }

    mp->d.ram.page_count = page_count;
    mp->d.ram.page_type  = page_type;

    for (e = 0; e < mp->entity_count; e++) {
        va = mp->entity_base + e * entity_size;
        fifo_enqueue(mp->f, &va, FALSE);
    }

    return mp;
}

/**
 * @brief 从内核堆申请内存创建内存池
 *
 * @details 一次性 vmm_malloc(entity_size × entity_count) 取得连续内存，
 *          再按实体大小切分，把每个实体的起始地址放入 FIFO 作为空闲表。
 *
 * @param[in] entity_size  单个实体字节数，必须非 0
 * @param[in] entity_count 实体个数，必须非 0
 *
 * @return 成功返回内存池指针；参数非法或内存不足返回 NULL
 *
 * @note entity_size * entity_count 以 uint32_t 计算，两个参数较大时乘积
 *       溢出，实际分配到的内存小于池声称的容量，后续按 entity_count
 *       切分出的实体地址会越界。属代码现状，本批仅登记不改。
 */
struct mempool *mempool_heap_create(uint32_t entity_size, uint32_t entity_count)
{
    uint32_t        e;
    virtual_addr_t  va;
    struct mempool *mp;

    if (!entity_size || !entity_count) {
        return NULL;
    }

    mp = vmm_zalloc(sizeof(struct mempool));

    if (!mp) {
        return NULL;
    }

    mp->type         = MEMPOOL_TYPE_HEAP;
    mp->entity_size  = entity_size;
    mp->entity_count = entity_count;

    mp->f            = fifo_alloc(sizeof(virtual_addr_t), mp->entity_count);

    if (!mp->f) {
        vmm_free(mp);
        return NULL;
    }

    mp->entity_base = (virtual_addr_t)vmm_malloc(entity_size * entity_count);

    if (!mp->entity_base) {
        fifo_free(mp->f);
        vmm_free(mp);
        return NULL;
    }

    for (e = 0; e < mp->entity_count; e++) {
        va = mp->entity_base + e * entity_size;
        fifo_enqueue(mp->f, &va, FALSE);
    }

    return mp;
}

/**
 * @brief 销毁内存池并释放其占用的资源
 *
 * @details 按池类型分别归还底层内存：RAW 池解除映射、RAM 池归还页池、
 *          HEAP 池交还内核堆；随后释放空闲表 FIFO 与池描述符。调用前
 *          必须保证没有未归还的实体。
 *
 * @param[in,out] mp 待销毁的内存池
 *
 * @return 成功返回 VMM_OK；mp 为 NULL 返回 VMM_ERR_FAIL；池类型非法返回
 *         VMM_ERR_INVALID；解除映射或归还页失败时返回底层错误码（此时
 *         描述符仍会被释放）
 */
int mempool_destroy(struct mempool *mp)
{
    int rc = VMM_OK;

    if (!mp) {
        return VMM_ERR_FAIL;
    }

    switch (mp->type) {
        case MEMPOOL_TYPE_RAW:
            rc = vmm_host_memory_unmap(mp->entity_base);
            break;

        case MEMPOOL_TYPE_RAM:
            rc = vmm_page_pool_free(mp->d.ram.page_type, mp->entity_base, mp->d.ram.page_count);
            break;

        case MEMPOOL_TYPE_HEAP:
            vmm_free((void *)mp->entity_base);
            break;

        default:
            return VMM_ERR_INVALID;
    };

    fifo_free(mp->f);

    vmm_free(mp);

    return rc;
}

/**
 * @brief 判断指针是否落在内存池的地址范围内
 *
 * @details 只做 [entity_base, entity_base + entity_count × entity_size]
 *          的区间比较，用于 mempool_free 的初步校验。
 *
 * @param[in] mp     内存池
 * @param[in] entity 待检查的指针
 *
 * @return 落在范围内返回 TRUE，否则返回 FALSE；任一参数为 NULL 返回 FALSE
 *
 * @note 右端点用了闭区间，恰好等于池末尾的地址也会通过；且未检查指针
 *       是否按 entity_size 对齐、是否为某个实体的首地址。属代码现状，本批仅登记不改。
 */
bool mempool_check_ptr(struct mempool *mp, void *entity)
{
    virtual_addr_t entity_va;

    if (!mp || !entity) {
        return FALSE;
    }

    entity_va = (virtual_addr_t)entity;

    if ((entity_va < mp->entity_base) || ((mp->entity_base + (mp->entity_count * mp->entity_size)) < entity_va)) {
        return FALSE;
    }

    return TRUE;
}

/**
 * @brief 查询内存池的类型
 *
 * @param[in] mp 内存池
 *
 * @return 池类型；mp 为 NULL 时返回 MEMPOOL_TYPE_UNKNOWN
 */
enum mempool_type mempool_get_type(struct mempool *mp)
{
    return (mp) ? mp->type : MEMPOOL_TYPE_UNKNOWN;
}

/**
 * @brief 查询内存池的实体总数（总容量）
 *
 * @param[in] mp 内存池
 *
 * @return 实体总数；mp 为 NULL 时返回 0
 */
uint32_t mempool_total_entities(struct mempool *mp)
{
    return (mp) ? mp->entity_count : 0;
}

/**
 * @brief 查询内存池当前空闲的实体个数
 *
 * @details 空闲实体记录在 FIFO 中，因此直接返回 FIFO 中已存元素个数。
 *
 * @param[in] mp 内存池
 *
 * @return 空闲实体个数；mp 为 NULL 时返回 0
 */
uint32_t mempool_free_entities(struct mempool *mp)
{
    return (mp) ? fifo_avail(mp->f) : 0;
}

/**
 * @brief 从内存池分配一个实体
 *
 * @details 从空闲 FIFO 队首取出一个实体地址，不做清零。
 *
 * @param[in,out] mp 内存池
 *
 * @return 成功返回实体地址；mp 为 NULL 或没有空闲实体时返回 NULL
 */
void *mempool_malloc(struct mempool *mp)
{
    virtual_addr_t entity_va;

    if (!mp) {
        return NULL;
    }

    if (fifo_dequeue(mp->f, &entity_va)) {
        return (void *)entity_va;
    }

    return NULL;
}

/**
 * @brief 从内存池分配一个实体并清零
 *
 * @details 先调用 mempool_malloc 取实体，成功后用 memset 把整个实体
 *          清零。
 *
 * @param[in,out] mp 内存池
 *
 * @return 成功返回清零后的实体地址；mp 为 NULL 或没有空闲实体时返回 NULL
 */
void *mempool_zalloc(struct mempool *mp)
{
    void *ret = mempool_malloc(mp);

    if (mp && ret) {
        memset(ret, 0, mp->entity_size);
    }

    return ret;
}

/**
 * @brief 把一个实体归还给内存池
 *
 * @details 先用 mempool_check_ptr 确认地址属于池范围，再把地址放回空闲
 *          FIFO 尾部。
 *
 * @param[in,out] mp     内存池
 * @param[in]     entity 待归还的实体地址
 *
 * @return 成功返回 VMM_OK；mp 为 NULL 返回 VMM_ERR_FAIL；地址不在池范围
 *         内返回 VMM_ERR_INVALID；空闲 FIFO 已满返回 VMM_ERR_NOSPC
 *
 * @note 不校验 entity 是否为已分配实体的首地址，重复释放同一地址会向
 *       FIFO 压入重复项，之后该地址可能被分配给两个使用者。
 *       属代码现状，本批仅登记不改。
 */
int mempool_free(struct mempool *mp, void *entity)
{
    virtual_addr_t entity_va;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!mp) {
        return VMM_ERR_FAIL;
    }

    if (!mempool_check_ptr(mp, entity)) {
        return VMM_ERR_INVALID;
    }

    entity_va = (virtual_addr_t)entity;

    if (!fifo_enqueue(mp->f, &entity_va, FALSE)) {
        return VMM_ERR_NOSPC;
    }

    return VMM_OK;
}
