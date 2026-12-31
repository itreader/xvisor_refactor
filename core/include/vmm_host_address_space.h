/**
 * Copyright (c) 2010 Himanshu Chauhan.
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
 * @file vmm_host_address_space.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @author Anup patel (anup@brainfault.org)
 * @brief 主机虚拟地址空间管理接口
 *
 * @details 提供页大小换算宏、内存映射标志，以及物理地址与虚拟地址
 *          映射、物理页/大页分配、跨地址空间读写和地址转换接口。
 */

#ifndef __VMM_HOST_ASPACE_H_
#define __VMM_HOST_ASPACE_H_

#include <vmm_macros.h>
#include <vmm_types.h>

/** @brief 页大小的对数（log2 字节数），即 2^12 = 4096 字节 */
#define VMM_PAGE_SHIFT            12
/** @brief 页大小（字节） */
#define VMM_PAGE_SIZE             order_size(VMM_PAGE_SHIFT)
/** @brief 页内偏移掩码 */
#define VMM_PAGE_MASK             order_mask(VMM_PAGE_SHIFT)

/** @brief 将地址按页大小向下对齐（清除页内偏移） */
#define VMM_PAGE_ALIGN(x)         order_align(x, VMM_PAGE_SHIFT)

/** @brief 将大小向上取整为页大小的整数倍 */
#define VMM_ROUNDUP2_PAGE_SIZE(x) roundup2_order_size(x, VMM_PAGE_SHIFT)

/** @brief 计算覆盖指定字节数所需的页数（向上取整） */
#define VMM_SIZE_TO_PAGE(x)       size_to_order(x, VMM_PAGE_SHIFT)

/** @brief 取指针或虚拟地址所在页的起始地址 */
#define VMM_PAGE_ADDR(ptr)        (((virtual_addr_t)(ptr)) & ~VMM_PAGE_MASK)

/** @brief 取指针或虚拟地址在页内的偏移 */
#define VMM_PAGE_OFFSET(ptr)      (((virtual_addr_t)(ptr)) & VMM_PAGE_MASK)

/** @brief 取相对指针所在页第 n 页的页起始地址
 *
 * 注意：与 Linux 不同，这里假定指针或虚拟地址指向连续内存。
 */
#define VMM_PAGE_NTH(ptr, n)      ((((virtual_addr_t)(ptr)) & ~VMM_PAGE_MASK) + ((n) << VMM_PAGE_SHIFT))

/** @brief 将地址向上对齐到页边界（用于页帧地址） */
#define VMM_PFN_ALIGN(x)          (((uint64_t)(x) + (VMM_PAGE_SIZE - 1)) & VMM_PAGE_MASK)

/** @brief 将字节地址向上取整为页帧号 */
#define VMM_PFN_UP(x)             (((x) + VMM_PAGE_SIZE - 1) >> VMM_PAGE_SHIFT)

/** @brief 将字节地址向下取整为页帧号 */
#define VMM_PFN_DOWN(x)           ((x) >> VMM_PAGE_SHIFT)

/** @brief 由页帧号计算页帧物理地址 */
#define VMM_PFN_PHYS(x)           ((physical_addr_t)(x) << VMM_PAGE_SHIFT)

/**
 * @brief 主机内存映射标志
 */
enum vmm_host_memory_flags {
    VMM_MEMORY_READABLE        = 0x00000001, /**< 可读 */
    VMM_MEMORY_WRITEABLE       = 0x00000002, /**< 可写 */
    VMM_MEMORY_EXECUTABLE      = 0x00000004, /**< 可执行 */
    VMM_MEMORY_CACHEABLE       = 0x00000008, /**< 可缓存 */
    VMM_MEMORY_BUFFERABLE      = 0x00000010, /**< 可缓冲（write buffer） */
    VMM_MEMORY_IO_DEVICE       = 0x00000020, /**< IO 设备内存 */
    VMM_MEMORY_DMA_COHERENT    = 0x00000040, /**< DMA 一致性内存 */
    VMM_MEMORY_DMA_NONCOHERENT = 0x00000080, /**< DMA 非一致性内存 */
};

/** @brief 常规内存映射标志（可读、可写、可执行、可缓存且可缓冲） */
#define VMM_MEMORY_FLAGS_NORMAL          (VMM_MEMORY_READABLE | VMM_MEMORY_WRITEABLE | VMM_MEMORY_EXECUTABLE | VMM_MEMORY_CACHEABLE | VMM_MEMORY_BUFFERABLE)

/** @brief 常规非缓存内存映射标志（可读、可写、可执行） */
#define VMM_MEMORY_FLAGS_NORMAL_NOCACHE  (VMM_MEMORY_READABLE | VMM_MEMORY_WRITEABLE | VMM_MEMORY_EXECUTABLE)

/** @brief 常规写通（write-through）内存映射标志（可缓存但不可缓冲） */
#define VMM_MEMORY_FLAGS_NORMAL_WT       (VMM_MEMORY_READABLE | VMM_MEMORY_WRITEABLE | VMM_MEMORY_EXECUTABLE | VMM_MEMORY_CACHEABLE)

/** @brief DMA 一致性内存映射标志 */
#define VMM_MEMORY_FLAGS_DMA_COHERENT    (VMM_MEMORY_READABLE | VMM_MEMORY_WRITEABLE | VMM_MEMORY_EXECUTABLE | VMM_MEMORY_DMA_COHERENT)

/** @brief DMA 非一致性内存映射标志 */
#define VMM_MEMORY_FLAGS_DMA_NONCOHERENT (VMM_MEMORY_READABLE | VMM_MEMORY_WRITEABLE | VMM_MEMORY_EXECUTABLE | VMM_MEMORY_DMA_NONCOHERENT)

/** @brief IO 设备内存映射标志 */
#define VMM_MEMORY_FLAGS_IO              (VMM_MEMORY_READABLE | VMM_MEMORY_WRITEABLE | VMM_MEMORY_EXECUTABLE | VMM_MEMORY_IO_DEVICE)

/**
 * @brief 获取主机内存映射哈希表的总条目数
 *
 * @return 哈希表条目总数
 */
uint32_t vmm_host_memory_map_hash_total_count(void);

/**
 * @brief 获取主机内存映射哈希表中的空闲条目数
 *
 * @return 空闲条目数
 */
uint32_t vmm_host_memory_map_hash_free_count(void);

/**
 * @brief 建立主机物理地址到虚拟地址的映射
 *
 * 若该物理区间已映射且属性一致，则增加引用计数并复用已有映射。
 *
 * @param pa 待映射的物理地址
 * @param size 映射大小（字节）
 * @param memory_flags 映射属性，使用 VMM_MEMORY_* 标志
 * @return 映射后的虚拟地址（含物理地址的页内偏移）；
 *         失败时触发 vmm_panic，不返回错误码
 */
virtual_addr_t vmm_host_memory_map(physical_addr_t pa, virtual_size_t size, uint32_t memory_flags);

/**
 * @brief 取消主机物理地址到虚拟地址的映射
 *
 * @param va 待取消映射的虚拟地址，内部按包含该地址的分配块处理
 * @return 成功返回 VMM_OK；找不到映射返回错误码；
 *         底层取消映射失败时返回其错误码
 *
 * @note 映射引用计数未归零时仅减少计数并返回 VMM_OK，不解除页表映射
 */
int vmm_host_memory_unmap(virtual_addr_t va);

/**
 * @brief 将 IO 物理内存映射到虚拟地址空间
 *
 * @param pa IO 物理地址
 * @param size 映射大小（字节）
 * @return 映射后的虚拟地址；失败时触发 vmm_panic
 */
static inline virtual_addr_t vmm_host_iomap(physical_addr_t pa, virtual_size_t size)
{
    return vmm_host_memory_map(pa, size, VMM_MEMORY_FLAGS_IO);
}

/**
 * @brief 解除 IO 虚拟地址映射
 *
 * @param va 待解除映射的虚拟地址
 * @return 成功返回 VMM_OK，失败返回错误码
 */
static inline int vmm_host_iounmap(virtual_addr_t va)
{
    return vmm_host_memory_unmap(va);
}

/**
 * @brief 获取主机大页大小的对数
 *
 * @return 大页大小的对数（log2 字节数），具体值由架构实现决定
 */
uint32_t vmm_host_huge_page_shift(void);

/**
 * @brief 获取主机大页的大小
 *
 * @return 大页大小（字节）
 */
virtual_size_t vmm_host_huge_page_size(void);

/**
 * @brief 分配指定数量的大页并建立映射
 *
 * @param page_count 大页数量
 * @param memory_flags 映射属性，使用 VMM_MEMORY_* 标志
 * @return 成功返回映射后的虚拟地址，失败返回 0
 */
virtual_addr_t vmm_host_alloc_huge_pages(uint32_t page_count, uint32_t memory_flags);

/**
 * @brief 释放大页及其虚拟地址映射
 *
 * @param page_va 大页区域的起始虚拟地址
 * @param page_count 大页数量
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_host_free_huge_pages(virtual_addr_t page_va, uint32_t page_count);

/**
 * @brief 分配物理页并建立映射，可指定物理地址对齐阶数
 *
 * @param page_count 页数量
 * @param align_order 物理地址对齐阶数（log2 字节数），小于页大小时
 *                    按页大小处理
 * @param memory_flags 映射属性，使用 VMM_MEMORY_* 标志
 * @return 成功返回映射后的虚拟地址，失败返回 0
 */
virtual_addr_t vmm_host_alloc_aligned_pages(uint32_t page_count, uint32_t align_order, uint32_t memory_flags);

/**
 * @brief 分配物理页并建立映射
 *
 * @param page_count 页数量
 * @param memory_flags 映射属性，使用 VMM_MEMORY_* 标志
 * @return 成功返回映射后的虚拟地址，失败返回 0
 */
virtual_addr_t vmm_host_alloc_pages(uint32_t page_count, uint32_t memory_flags);

/**
 * @brief 释放物理页及其虚拟地址映射
 *
 * @param page_va 页区域的起始虚拟地址
 * @param page_count 页数量
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_host_free_pages(virtual_addr_t page_va, uint32_t page_count);

/**
 * @brief 主机虚拟地址转物理地址
 *
 * @param va 待转换的虚拟地址
 * @param pa 输出参数，返回对应的物理地址，可为 NULL
 * @return 成功返回 VMM_OK，失败返回架构相关错误码
 */
int vmm_host_virtualAddr_to_physicalAddr(virtual_addr_t va, physical_addr_t *pa);

/**
 * @brief 主机物理地址转虚拟地址
 *
 * @param pa 待转换的物理地址
 * @param va 输出参数，返回对应的虚拟地址，可为 NULL
 * @return 成功返回 VMM_OK；该物理地址未映射时返回 VMM_ERR_NOTAVAIL
 */
int vmm_host_physicalAddr_to_virtualAddr(physical_addr_t pa, virtual_addr_t *va);

/**
 * @brief 从主机物理地址读取数据
 *
 * 逐页建立临时映射完成读取，每页操作期间关闭中断。
 *
 * @param hpa 主机物理地址
 * @param dst 目标缓冲区指针
 * @param len 要读取的字节数
 * @param cacheable 临时映射是否使用可缓存属性
 * @return 实际读取的字节数；映射或读取失败时提前结束，
 *         返回值可能小于 len
 */
uint32_t vmm_host_memory_read(physical_addr_t hpa, void *dst, uint32_t len, bool cacheable);

/**
 * @brief 向主机物理地址写入数据
 *
 * 逐页建立临时映射完成写入，每页操作期间关闭中断。
 *
 * @param hpa 主机物理地址
 * @param src 源缓冲区指针
 * @param len 要写入的字节数
 * @param cacheable 临时映射是否使用可缓存属性
 * @return 实际写入的字节数；映射或写入失败时提前结束，
 *         返回值可能小于 len
 */
uint32_t vmm_host_memory_write(physical_addr_t hpa, void *src, uint32_t len, bool cacheable);

/**
 * @brief 用指定字节值填充主机物理地址区域
 *
 * @param hpa 主机物理地址
 * @param byte 填充字节值
 * @param len 要填充的字节数
 * @param cacheable 临时映射是否使用可缓存属性
 * @return 累计处理的字节数；底层写入不足一个分块时提前结束
 *
 * @note 每次循环按整个分块累加计数，底层仅部分写入时返回值可能
 *       大于实际写入的字节数
 */
uint32_t vmm_host_memory_set(physical_addr_t hpa, uint8_t byte, uint32_t len, bool cacheable);

/**
 * @brief 释放初始化完成后不再使用的内存
 *
 * @return 释放的初始化内存大小（KB）
 */
uint32_t vmm_host_free_initmem(void);

/**
 * @brief 初始化主机地址空间
 *
 * 启动 CPU 完成 RAM bank、虚拟地址池、RAM 管理、映射哈希及保留区
 * 的初始化；从 CPU 仅完成架构相关的地址空间初始化。
 *
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_host_address_space_init(void);

#endif /* __VMM_HOST_ASPACE_H_ */
