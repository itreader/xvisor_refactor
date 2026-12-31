/**
 * Copyright (c) 2017 Anup Patel.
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
 * @file vmm_share_memory.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 共享内存子系统接口
 *
 * @details 共享内存段是一块物理连续的主机 RAM，可被多个客户机内存
 *          区域引用；段通过引用计数管理生命周期，计数归零时自动释放。
 */
#ifndef __VMM_SHMEM_H__
#define __VMM_SHMEM_H__

#include <libs/list.h>
#include <libs/xref.h>
#include <vmm_limits.h>
#include <vmm_types.h>

/**
 * @brief 共享内存段
 *
 * 描述一块可在多个客户机之间共享的物理连续内存区域。
 */
typedef struct vmm_share_memory {
    double_list_t   head;                      /**< 全局共享内存链表节点 */
    struct xref     ref_count;                 /**< 引用计数，归零时释放该共享内存段 */
    char            name[VMM_FIELD_NAME_SIZE]; /**< 共享内存段名称（全局唯一） */
    physical_addr_t addr;                      /**< 主机物理起始地址 */
    physical_size_t size;                      /**< 段实际大小（字节，按页和对齐阶向上取整） */
    uint32_t        align_order;               /**< 物理内存对齐阶，即按 2^align_order 字节对齐 */
    void *private;                             /**< 调用者私有数据 */
} vmm_share_memory_t;

/**
 * @brief 从共享内存段读取数据
 *
 * @param share_memory 共享内存段指针
 * @param off 段内字节偏移
 * @param dst 接收数据的缓冲区
 * @param len 读取的字节数
 * @param cacheable 是否按可缓存方式访问
 * @return 实际读取的字节数；参数为空或 off + len 超出段大小时返回 0
 */
uint32_t vmm_share_memory_read(vmm_share_memory_t *share_memory, physical_addr_t off, void *dst, uint32_t len, bool cacheable);

/**
 * @brief 向共享内存段写入数据
 *
 * @param share_memory 共享内存段指针
 * @param off 段内字节偏移
 * @param src 待写入数据的源缓冲区
 * @param len 写入的字节数
 * @param cacheable 是否按可缓存方式访问
 * @return 实际写入的字节数；参数为空或 off + len 超出段大小时返回 0
 */
uint32_t vmm_share_memory_write(vmm_share_memory_t *share_memory, physical_addr_t off, void *src, uint32_t len, bool cacheable);

/**
 * @brief 用指定字节填充共享内存段
 *
 * @param share_memory 共享内存段指针
 * @param off 段内字节偏移
 * @param byte 填充字节值
 * @param len 填充的字节数
 * @param cacheable 是否按可缓存方式访问
 * @return 实际填充的字节数；参数为空或 off + len 超出段大小时返回 0
 */
uint32_t vmm_share_memory_set(vmm_share_memory_t *share_memory, physical_addr_t off, uint8_t byte, uint32_t len, bool cacheable);

/**
 * @brief 遍历所有共享内存段
 *
 * @param iter 迭代回调，参数为当前共享内存段和 private；返回非 0 时
 *             提前结束遍历
 * @param private 传给回调的私有数据
 * @return VMM_OK 表示遍历完成；VMM_ERR_INVALID 表示 iter 为空；
 *         否则返回提前结束时的回调返回值
 */
int vmm_share_memory_iterate(int (*iter)(vmm_share_memory_t *, void *), void *private);

/**
 * @brief 获取共享内存段的数量
 *
 * @return 当前已创建的共享内存段数量
 */
uint32_t vmm_share_memory_count(void);

/**
 * @brief 按名称查找共享内存段
 *
 * @param name 共享内存段名称
 * @return 匹配的共享内存段指针，且已增加其引用计数（调用者用完后
 *         必须调用 vmm_share_memory_dref）；未找到或 name 为空时返回 NULL
 */
vmm_share_memory_t *vmm_share_memory_find_byname(const char *name);

/**
 * @brief 增加共享内存段的引用计数
 *
 * @param share_memory 共享内存段指针；为空时直接返回
 */
void vmm_share_memory_ref(vmm_share_memory_t *share_memory);

/**
 * @brief 减少共享内存段的引用计数
 *
 * @param share_memory 共享内存段指针；为空时直接返回
 *
 * @note 引用计数归零时释放该共享内存段。
 */
void vmm_share_memory_dref(vmm_share_memory_t *share_memory);

/**
 * @brief 创建共享内存段
 *
 * @param name 共享内存段名称，必须非空且全局唯一
 * @param size 请求大小（字节），实际分配大小按页和对齐阶向上取整
 * @param align_order 物理内存对齐阶，即按 2^align_order 字节对齐，须在
 *                    VMM_PAGE_SHIFT 与 BITS_PER_LONG 之间（不含后者）
 * @param private 调用者私有数据
 * @return 成功返回共享内存段指针；失败返回错误指针，可用 VMM_IS_ERR
 *         判断，并用 VMM_ERR_PTR 取得错误码（VMM_ERR_INVALID、
 *         VMM_ERR_EXIST 或 VMM_ERR_NOMEM）
 */
vmm_share_memory_t *vmm_share_memory_create(const char *name, physical_size_t size, uint32_t align_order, void *private);

/**
 * @brief 释放对共享内存段的一次引用
 *
 * @param share_memory 共享内存段指针；为空时直接返回
 *
 * @note 该接口只减少引用计数，计数归零时才真正销毁共享内存段。
 */
static inline void vmm_share_memory_destroy(vmm_share_memory_t *share_memory)
{
    if (share_memory) {
        vmm_share_memory_dref(share_memory);
    }
}

/**
 * @brief 获取共享内存段的名称
 *
 * @param share_memory 共享内存段指针
 * @return 名称指针；share_memory 为空时返回 NULL
 */
static inline const char *vmm_share_memory_get_name(vmm_share_memory_t *share_memory)
{
    return (share_memory) ? share_memory->name : NULL;
}

/**
 * @brief 获取共享内存段的主机物理起始地址
 *
 * @param share_memory 共享内存段指针
 * @return 主机物理起始地址；share_memory 为空时返回 0
 */
static inline physical_addr_t vmm_share_memory_get_addr(vmm_share_memory_t *share_memory)
{
    return (share_memory) ? share_memory->addr : 0x0;
}

/**
 * @brief 获取共享内存段的大小
 *
 * @param share_memory 共享内存段指针
 * @return 段大小（字节）；share_memory 为空时返回 0
 */
static inline physical_size_t vmm_share_memory_get_size(vmm_share_memory_t *share_memory)
{
    return (share_memory) ? share_memory->size : 0x0;
}

/**
 * @brief 获取共享内存段的物理内存对齐阶
 *
 * @param share_memory 共享内存段指针
 * @return 对齐阶；share_memory 为空时返回 0
 */
static inline uint32_t vmm_share_memory_get_align_order(vmm_share_memory_t *share_memory)
{
    return (share_memory) ? share_memory->align_order : 0;
}

/**
 * @brief 获取共享内存段的引用计数
 *
 * @param share_memory 共享内存段指针
 * @return 当前引用计数；share_memory 为空时返回 0
 */
static inline long vmm_share_memory_get_ref_count(vmm_share_memory_t *share_memory)
{
    return (share_memory) ? xref_val(&share_memory->ref_count) : 0;
}

/**
 * @brief 获取共享内存段的私有指针
 *
 * @param share_memory 共享内存段指针
 * @return 私有指针；share_memory 为空时返回 NULL
 */
static inline void *vmm_share_memory_get_private(vmm_share_memory_t *share_memory)
{
    return (share_memory) ? share_memory->private : NULL;
}

/**
 * @brief 设置共享内存段的私有指针
 *
 * @param share_memory 共享内存段指针；为空时不做任何操作
 * @param private 要设置的私有指针
 */
static inline void vmm_share_memory_set_private(vmm_share_memory_t *share_memory, void *private)
{
    if (share_memory) {
        share_memory->private = private;
    }
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










int vmm_share_memory_init(void);

#endif
