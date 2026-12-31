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
 * @file vmm_host_virtual_address_pool.h
 * @author Anup patel (anup@brainfault.org)
 * @brief 主机虚拟地址池管理接口
 *
 * @details 基于伙伴分配器管理一段连续的虚拟地址区间，提供虚拟地址
 *          分配、预留、查找、释放、地址范围检查及状态统计接口。
 */

#ifndef __VMM_HOST_VIRTUAL_ADDR_POOL_H_
#define __VMM_HOST_VIRTUAL_ADDR_POOL_H_

#include <vmm_types.h>

struct vmm_char_device;
typedef struct vmm_char_device vmm_char_device_t;

/**
 * @brief 从主机虚拟地址池分配虚拟地址区间
 *
 * @param va 输出参数，成功时写入分配到的虚拟地址
 * @param size 请求分配的字节数
 * @return 成功返回 VMM_OK；va 为空返回 VMM_ERR_INVALID；
 *         其余为伙伴分配器错误码
 */
int vmm_host_virtual_address_pool_alloc(virtual_addr_t *va, virtual_size_t size);

/**
 * @brief 在虚拟地址池中预留指定范围的地址
 *
 * 预留后的区间不会被后续分配使用。
 *
 * @param va 预留区间的起始虚拟地址
 * @param size 预留的字节数
 * @return 成功返回 VMM_OK；区间超出地址池范围返回 VMM_ERR_FAIL；
 *         其余为伙伴分配器错误码
 */
int vmm_host_virtual_address_pool_reserve(virtual_addr_t va, virtual_size_t size);

/**
 * @brief 查找包含指定虚拟地址的已分配块
 *
 * @param va 待查找的虚拟地址
 * @param alloc_va 输出参数，返回所在分配块的起始地址，可为 NULL
 * @param alloc_sz 输出参数，返回所在分配块的大小，可为 NULL
 * @return 成功返回 VMM_OK；未找到或失败返回伙伴分配器错误码
 */
int vmm_host_virtual_address_pool_find(virtual_addr_t va, virtual_addr_t *alloc_va, virtual_size_t *alloc_sz);

/**
 * @brief 释放虚拟地址池中的指定区间
 *
 * @param va 要释放的起始虚拟地址
 * @param size 要释放的字节数
 * @return 成功返回 VMM_OK；区间超出地址池范围返回 VMM_ERR_FAIL；
 *         其余为伙伴分配器错误码
 */
int vmm_host_virtual_address_pool_free(virtual_addr_t va, virtual_size_t size);

/**
 * @brief 检查虚拟地址池中指定地址是否空闲
 *
 * @param va 待检查的虚拟地址
 * @return 地址在池内且未被分配返回 TRUE，否则返回 FALSE
 */
bool vmm_host_virtual_address_pool_page_isfree(virtual_addr_t va);

/**
 * @brief 获取虚拟地址池当前空闲的页数
 *
 * @return 空闲页数
 */
uint32_t vmm_host_virtual_address_pool_free_page_count(void);

/**
 * @brief 获取虚拟地址池的总页数
 *
 * @return 总页数
 */
uint32_t vmm_host_virtual_address_pool_total_page_count(void);

/**
 * @brief 获取虚拟地址池的起始地址
 *
 * @return 起始虚拟地址
 */
virtual_addr_t vmm_host_virtual_address_pool_base(void);

/**
 * @brief 获取虚拟地址池的总大小
 *
 * @return 总大小（字节）
 */
virtual_size_t vmm_host_virtual_address_pool_size(void);

/**
 * @brief 检查虚拟地址是否位于地址池范围内
 *
 * @param addr 待检查的虚拟地址
 * @return 地址在池内返回 TRUE，否则返回 FALSE
 */
bool vmm_host_virtual_address_pool_isvalid(virtual_addr_t addr);

/**
 * @brief 估算虚拟地址池所需的管理（House-Keeping）内存大小
 *
 * @param size 虚拟地址池的总大小（字节）
 * @return 所需管理内存的字节数（池大小的 1/256）
 */
virtual_size_t vmm_host_virtual_address_pool_estimate_hksize(virtual_size_t size);

/**
 * @brief 将虚拟地址池的分配状态输出到字符设备
 *
 * @param cdev 输出目标字符设备
 * @return 始终返回 VMM_OK
 */
int vmm_host_virtual_address_pool_print_state(vmm_char_device_t *cdev);

/**
 * @brief 初始化主机虚拟地址池
 *
 * @param base 虚拟地址池的起始虚拟地址
 * @param size 虚拟地址池的总大小（字节）
 * @param hkbase 内部管理内存区的起始虚拟地址，须位于池范围内
 * @return 成功返回 VMM_OK；hkbase 越界返回 VMM_ERR_FAIL；
 *         其余为伙伴分配器错误码
 */
int vmm_host_virtual_address_pool_init(virtual_addr_t base, virtual_size_t size, virtual_addr_t hkbase);

#endif /* __VMM_HOST_VIRTUAL_ADDR_POOL_H_ */
