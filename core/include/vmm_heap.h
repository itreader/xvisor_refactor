/**
 * Copyright (c) 2010 Himanshu Chauhan.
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
 * @file vmm_heap.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @author Anup Patel (anup@brainfault.org)
 * @author Ankit Jindal (thatsjindal@gmail.com)
 * @brief 堆管理接口
 *
 * @details 提供普通堆与 DMA 堆的分配/释放、物理地址与虚拟地址转换、
 *          DMA 缓冲区映射及缓存同步接口。
 */
#ifndef _VMM_HEAP_H__
#define _VMM_HEAP_H__

#include <vmm_types.h>

struct vmm_char_device;
typedef struct vmm_char_device vmm_char_device_t;

/**
 * @brief 从普通堆分配内存
 *
 * @param size 请求的字节数
 * @return 成功返回内存指针；size 为 0 或分配失败返回 NULL
 */
void *vmm_malloc(virtual_size_t size);

/**
 * @brief 从普通堆分配并清零内存
 *
 * @param size 请求的字节数
 * @return 成功返回已清零的内存指针，失败返回 NULL
 */
void *vmm_zalloc(virtual_size_t size);

/**
 * @brief 从普通堆分配并清零数组内存
 *
 * @param element_count 元素个数，为 0 时按 1 处理
 * @param element_size 每个元素的字节数
 * @return 成功返回已清零的内存指针，失败返回 NULL
 */
void *vmm_calloc(virtual_size_t element_count, virtual_size_t element_size);

/**
 * @brief 复制字符串到新分配的普通堆内存
 *
 * @param str 待复制的字符串
 * @return 成功返回新字符串指针；str 为 NULL 或分配失败返回 NULL
 */
char *vmm_strdup(const char *str);

/**
 * @brief 复制常量字符串
 *
 * @param str 待复制的字符串
 * @return 成功返回新字符串指针，失败返回 NULL
 */
static inline const char *vmm_strdup_const(const char *str)
{
    return vmm_strdup(str);
}

/**
 * @brief 查询分配块中从给定指针起可用的字节数
 *
 * @param ptr 由普通堆分配返回的指针
 * @return 可用字节数；查找失败返回 0
 */
virtual_size_t vmm_alloc_size(const void *ptr);

/**
 * @brief 释放普通堆内存
 *
 * @param ptr 由普通堆分配返回的指针
 */
void vmm_free(void *ptr);

/**
 * @brief 将物理地址转换为普通堆可访问的虚拟地址
 *
 * @param pa 待转换的物理地址
 * @return 成功返回虚拟地址，无法转换返回 NULL
 *
 * @note 当前代码树中未找到该接口的实现
 */
void *vmm_normal_physicalAddr_to_virtualAddr(physical_addr_t pa);

/**
 * @brief 将普通堆虚拟地址转换为物理地址
 *
 * @param va 待转换的虚拟地址
 * @return 成功返回物理地址，无法转换返回 NULL
 *
 * @note 当前代码树中未找到该接口的实现
 */
void *vmm_normal_virtualAddr_to_physicalAddr(virtual_addr_t va);

/**
 * @brief 获取普通堆的起始虚拟地址
 *
 * @return 普通堆的起始虚拟地址
 */
virtual_addr_t vmm_normal_heap_start_va(void);

/**
 * @brief 获取普通堆的总大小
 *
 * @return 总大小（字节）
 */
virtual_size_t vmm_normal_heap_size(void);

/**
 * @brief 获取普通堆管理元数据的大小
 *
 * @return 管理元数据大小（字节）
 */
virtual_size_t vmm_normal_heap_hksize(void);

/**
 * @brief 获取普通堆的空闲内存大小
 *
 * @return 空闲内存大小（字节）
 */
virtual_size_t vmm_normal_heap_free_size(void);

/**
 * @brief 将普通堆的分配状态输出到字符设备
 *
 * @param cdev 输出目标字符设备
 * @return 始终返回 VMM_OK
 */
int vmm_normal_heap_print_state(vmm_char_device_t *cdev);

/**
 * @brief 初始化普通堆
 *
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_heap_init(void);

/**
 * @brief DMA 传输方向
 */
enum vmm_dma_direction {
    DMA_BIDIRECTIONAL = 0, /**< 双向传输 */
    DMA_TO_DEVICE     = 1, /**< 内存到设备 */
    DMA_FROM_DEVICE   = 2, /**< 设备到内存 */
    DMA_NONE          = 3, /**< 无数据传输 */
};

/**
 * @brief 从 DMA 堆分配内存
 *
 * @param size 请求的字节数
 * @return 成功返回内存指针；size 为 0 或分配失败返回 NULL
 */
void *vmm_dma_malloc(virtual_size_t size);

/**
 * @brief 从 DMA 堆分配并清零内存
 *
 * @param size 请求的字节数
 * @return 成功返回已清零的内存指针，失败返回 NULL
 */
void *vmm_dma_zalloc(virtual_size_t size);

/**
 * @brief 从 DMA 堆分配并清零内存，同时返回其物理地址
 *
 * @param size 请求的字节数
 * @param paddr 输出参数，成功转换为物理地址时写入
 * @return 成功返回已清零的内存指针，失败返回 NULL
 *
 * @note CONFIG_IOMMU 启用时该接口尚未支持，会触发 BUG；
 *       物理地址转换失败时 *paddr 不被写入
 */
void *vmm_dma_zalloc_phy(virtual_size_t size, physical_addr_t *paddr);

/**
 * @brief 将 DMA 物理地址转换为虚拟地址
 *
 * @param pa 待转换的 DMA 物理地址
 * @return 对应的虚拟地址；转换失败触发 BUG_ON
 */
virtual_addr_t vmm_dma_physicalAddr_to_virtualAddr(physical_addr_t pa);

/**
 * @brief 将 DMA 虚拟地址转换为物理地址
 *
 * @param va 待转换的虚拟地址
 * @return 对应的 DMA 物理地址；转换失败触发 BUG_ON
 */
physical_addr_t vmm_dma_virtualAddr_to_physicalAddr(virtual_addr_t va);

/**
 * @brief 判断指针是否位于 DMA 堆范围内
 *
 * @param va 待检查的指针
 * @return 位于 DMA 堆范围内返回非 0，否则返回 0
 */
int vmm_is__dma(void *va);

/**
 * @brief 将 DMA 缓冲区的所有权交给设备
 *
 * @param start 缓冲区起始虚拟地址
 * @param end 缓冲区结束虚拟地址（不含）
 * @param dir 传输方向
 *
 * @note dir 为 DMA_FROM_DEVICE 时使数据缓存失效，其它方向清洗
 *       数据缓存；外层缓存按相同方式失效或清洗
 */
void vmm_dma_sync_for_device(virtual_addr_t start, virtual_addr_t end, enum vmm_dma_direction dir);

/**
 * @brief 将 DMA 缓冲区的所有权收回给 CPU
 *
 * @param start 缓冲区起始虚拟地址
 * @param end 缓冲区结束虚拟地址（不含）
 * @param dir 传输方向
 *
 * @note 仅当 dir 为 DMA_FROM_DEVICE 或 DMA_BIDIRECTIONAL 时使数据
 *       缓存和外层缓存失效，其它方向不进行操作
 */
void vmm_dma_sync_for_cpu(virtual_addr_t start, virtual_addr_t end, enum vmm_dma_direction dir);

/**
 * @brief 映射 DMA 缓冲区供设备使用
 *
 * 先按方向同步缓存，再将虚拟地址转换为 DMA 物理地址返回。
 *
 * @param vaddr 缓冲区起始虚拟地址
 * @param size 缓冲区大小（字节）
 * @param dir 传输方向
 * @return 缓冲区的 DMA 物理地址；地址转换失败触发 BUG_ON
 */
physical_addr_t vmm_dma_map(virtual_addr_t vaddr, virtual_size_t size, enum vmm_dma_direction dir);

/**
 * @brief 解除 DMA 缓冲区映射
 *
 * 由 DMA 物理地址得到虚拟地址后，按方向将缓存同步给 CPU。
 *
 * @param daddr 缓冲区的 DMA 物理地址
 * @param size 缓冲区大小（字节）
 * @param dir 传输方向
 */
void vmm_dma_unmap(physical_addr_t daddr, physical_size_t size, enum vmm_dma_direction dir);

/**
 * @brief 查询 DMA 分配块中从给定指针起可用的字节数
 *
 * @param ptr 由 DMA 堆分配返回的指针
 * @return 可用字节数；查找失败返回 0
 */
virtual_size_t vmm_dma_alloc_size(const void *ptr);

/**
 * @brief 释放 DMA 堆内存
 *
 * @param ptr 由 DMA 堆分配返回的指针
 */
void vmm_dma_free(void *ptr);

/**
 * @brief 获取 DMA 堆的起始虚拟地址
 *
 * @return DMA 堆的起始虚拟地址
 */
virtual_addr_t vmm_dma_heap_start_va(void);

/**
 * @brief 获取 DMA 堆的总大小
 *
 * @return 总大小（字节）
 */
virtual_size_t vmm_dma_heap_size(void);

/**
 * @brief 获取 DMA 堆管理元数据的大小
 *
 * @return 管理元数据大小（字节）
 */
virtual_size_t vmm_dma_heap_hksize(void);

/**
 * @brief 获取 DMA 堆的空闲内存大小
 *
 * @return 空闲内存大小（字节）
 */
virtual_size_t vmm_dma_heap_free_size(void);

/**
 * @brief 将 DMA 堆的分配状态输出到字符设备
 *
 * @param cdev 输出目标字符设备
 * @return 始终返回 VMM_OK
 */
int vmm_dma_heap_print_state(vmm_char_device_t *cdev);

/**
 * @brief 初始化 DMA 堆
 *
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_dma_heap_init(void);

#endif
