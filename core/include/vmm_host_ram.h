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
 * @file vmm_host_ram.h
 * @author Anup patel (anup@brainfault.org)
 * @brief 主机物理内存（RAM）管理接口
 *
 * @details 管理主机物理内存 bank、页帧位图、保留区域以及可选的
 *          缓存着色（color）分配策略。
 */

#ifndef __VMM_HOST_RAM_H_
#define __VMM_HOST_RAM_H_

#include <vmm_limits.h>
#include <vmm_types.h>

/**
 * @brief 主机内存 bank 的缓存着色（color）操作集
 *
 * 用于按缓存着色约束物理内存分配，驱动可实现该接口并通过
 * vmm_host_ram_set_color_ops() 注册。
 */
struct vmm_host_ram_color_ops {
    char name[VMM_FIELD_NAME_SIZE];                                                               /**< 操作集名称，用于状态输出 */
    uint32_t (*num_colors)(void *private);                                                        /**< 返回支持的缓存颜色数量 */
    uint32_t (*color_order)(void *private);                                                       /**< 返回颜色块的阶数（log2 字节数） */
    bool (*color_match)(physical_addr_t pa, physical_size_t size, uint32_t color, void *private); /**< 判断物理区间是否匹配指定颜色 */
};

/**
 * @brief 设置主机物理内存的着色操作集
 *
 * @param ops 操作集指针；为 NULL 时恢复默认操作集
 * @param private 传给着色回调的私有数据
 *
 * @note ops 非 NULL 但回调不完整，或颜色数量/阶数不合法时，
 *       本次设置被忽略且不改变当前操作集
 */
void vmm_host_ram_set_color_ops(struct vmm_host_ram_color_ops *ops, void *private);

/**
 * @brief 获取当前着色操作集的名称
 *
 * @return 操作集名称字符串
 */
const char *vmm_host_ram_color_ops_name(void);

/**
 * @brief 获取当前支持的缓存颜色数量
 *
 * @return 颜色数量
 */
uint32_t vmm_host_ram_color_count(void);

/**
 * @brief 获取当前颜色块的阶数
 *
 * @return 颜色块的阶数（log2 字节数）
 */
uint32_t vmm_host_ram_color_order(void);

/**
 * @brief 分配一个指定颜色的颜色块
 *
 * @param pa 输出参数，返回分配到的物理地址
 * @param color 目标缓存颜色
 * @return 成功返回分配到的字节数（1 << color_order），失败返回 0
 */
physical_size_t vmm_host_ram_color_alloc(physical_addr_t *pa, uint32_t color);

/**
 * @brief 从主机物理内存中分配连续内存
 *
 * @param pa 输出参数，返回分配到的物理地址
 * @param size 请求的字节数，内部按 align_order 向上取整
 * @param align_order 对齐阶数（log2 字节数）
 * @return 成功返回实际分配的字节数，失败返回 0
 */
physical_size_t vmm_host_ram_alloc(physical_addr_t *pa, physical_size_t size, uint32_t align_order);

/**
 * @brief 将物理内存区间标记为已占用（预留）
 *
 * @param pa 区间起始物理地址
 * @param size 区间大小（字节）
 * @return 成功返回 VMM_OK；区间不在任何 bank 内返回 VMM_ERR_INVALID；
 *         空间不足或已被占用返回 VMM_ERR_NOSPC
 */
int vmm_host_ram_reserve(physical_addr_t pa, physical_size_t size);

/**
 * @brief 将物理内存区间标记为空闲
 *
 * @param pa 区间起始物理地址
 * @param size 区间大小（字节）
 * @return 成功返回 VMM_OK；区间不在任何 bank 内返回 VMM_ERR_INVALID
 */
int vmm_host_ram_free(physical_addr_t pa, physical_size_t size);

/**
 * @brief 检查指定物理地址所在页帧是否空闲
 *
 * @param pa 待检查的物理地址
 * @return 页帧空闲返回 TRUE，否则返回 FALSE
 */
bool vmm_host_ram_frame_isfree(physical_addr_t pa);

/**
 * @brief 获取所有内存 bank 的空闲页帧总数
 *
 * @return 空闲页帧总数
 */
uint32_t vmm_host_ram_total_free_frames(void);

/**
 * @brief 获取所有内存 bank 的页帧总数
 *
 * @return 页帧总数
 */
uint32_t vmm_host_ram_total_frame_count(void);

/**
 * @brief 获取主机物理内存中最低的 bank 起始地址
 *
 * @return 最小的 bank 起始物理地址；没有 bank 时返回 (physical_addr_t)-1
 */
physical_addr_t vmm_host_ram_start(void);

/**
 * @brief 获取主机物理内存中最高的 bank 结束地址
 *
 * @return 最大的 bank 结束物理地址（含）；没有 bank 时返回 0
 */
physical_addr_t vmm_host_ram_end(void);

/**
 * @brief 获取所有内存 bank 的总大小
 *
 * @return 总大小（字节）
 */
physical_size_t vmm_host_ram_total_size(void);

/**
 * @brief 获取内存 bank 的数量
 *
 * @return bank 数量
 */
uint32_t vmm_host_ram_bank_count(void);

/**
 * @brief 获取指定内存 bank 的起始地址
 *
 * @param bank bank 编号
 * @return 起始物理地址；编号无效返回 0
 */
physical_addr_t vmm_host_ram_bank_start(uint32_t bank);

/**
 * @brief 获取指定内存 bank 的大小
 *
 * @param bank bank 编号
 * @return 大小（字节）；编号无效返回 0
 */
physical_size_t vmm_host_ram_bank_size(uint32_t bank);

/**
 * @brief 获取指定内存 bank 的页帧数量
 *
 * @param bank bank 编号
 * @return 页帧数量；编号无效返回 0
 */
uint32_t vmm_host_ram_bank_frame_count(uint32_t bank);

/**
 * @brief 获取指定内存 bank 的空闲页帧数量
 *
 * @param bank bank 编号
 * @return 空闲页帧数量；编号无效返回 0
 */
uint32_t vmm_host_ram_bank_free_frames(uint32_t bank);

/**
 * @brief 估算页帧位图所需的管理（House-Keeping）内存大小
 *
 * @return 所需管理内存的字节数；bank 数量获取失败或非法时返回 0
 *
 * @note 某个 bank 的大小获取失败时，返回此前已累计的大小
 */
virtual_size_t vmm_host_ram_estimate_hksize(void);

/**
 * @brief 初始化主机物理内存管理
 *
 * @param hkbase 页帧位图管理内存的起始虚拟地址，按 bank 顺序依次分配
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_host_ram_init(virtual_addr_t hkbase);

#endif /* __VMM_HOST_RAM_H_ */
