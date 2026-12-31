/**
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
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
 * @file vmm_host_extend_irq.h
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @author Anup Patel (anup@brainfault.org)
 * @brief 主机扩展中断（Extended IRQ）支持接口
 *
 * @details 在 CONFIG_HOST_IRQ_COUNT 之后扩展主机中断号空间，提供
 *          中断区域分配/释放、描述符映射创建/销毁及调试输出接口。
 */

#ifndef _VMM_HOST_IRQEXT_H__
#define _VMM_HOST_IRQEXT_H__

#include <vmm_host_irq.h>
#include <vmm_types.h>

struct vmm_char_device;
typedef struct vmm_char_device vmm_char_device_t;

/**
 * @brief 获取扩展中断号对应的中断描述符
 *
 * @param hirq 主机中断号
 * @return 中断描述符指针；非扩展中断或尚未创建映射时返回 NULL
 */
vmm_host_irq_t *__vmm_host_extend_irq_get(uint32_t hirq);

/**
 * @brief 在扩展中断空间分配一段连续的中断号
 *
 * 空间不足时会自动扩展中断表后重试。
 *
 * @param size 请求的连续中断数量
 * @return 成功返回分配的起始主机中断号（不小于
 *         CONFIG_HOST_IRQ_COUNT），失败返回负错误码
 */
int vmm_host_extend_irq_alloc_region(uint32_t size);

/**
 * @brief 释放扩展中断空间中已分配的区域
 *
 * @param hirq 区域起始主机中断号
 * @param size 区域大小（中断数量）
 * @return 成功返回 VMM_OK；hirq 非法或超出已扩展范围返回
 *         VMM_ERR_INVALID
 */
int vmm_host_extend_irq_free_region(uint32_t hirq, uint32_t size);

/**
 * @brief 为扩展中断创建描述符映射
 *
 * 若该中断号的描述符已存在则直接返回成功。
 *
 * @param hirq 主机中断号
 * @param hw_irq_num 对应的硬件中断号
 * @return 成功返回 VMM_OK；中断号非法返回 VMM_ERR_INVALID；
 *         描述符分配失败返回 VMM_ERR_NOMEM
 */
int vmm_host_extend_irq_create_mapping(uint32_t hirq, uint32_t hw_irq_num);

/**
 * @brief 销毁扩展中断的描述符映射
 *
 * @param hirq 主机中断号
 * @return 成功返回 VMM_OK；中断号非法或超出已扩展范围返回
 *         VMM_ERR_INVALID
 */
int vmm_host_extend_irq_dispose_mapping(uint32_t hirq);

/**
 * @brief 输出扩展中断的统计与位图信息
 *
 * @param cdev 输出目标字符设备
 */
void vmm_host_extend_irq_debug_dump(vmm_char_device_t *cdev);

/**
 * @brief 初始化主机扩展中断子系统
 *
 * @return 始终返回 VMM_OK
 */
int vmm_host_extend_irq_init(void);

/**
 * @brief 获取当前已扩展的中断数量
 *
 * @return 扩展中断数量
 */
uint32_t vmm_host_extend_irq_count(void);

#endif /* _VMM_HOST_IRQEXT_H__ */
