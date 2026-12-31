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
 * @file vmm_block_partition.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 块设备分区管理接口
 *
 * @details 定义分区管理器及其注册接口。管理器负责识别原始块设备上的
 *          分区格式并创建子设备；分区解析由后台 "partd" 线程完成，
 *          块设备注册/注销通过通知链触发解析和清理。
 */

#ifndef __VMM_BLOCKPART_H_
#define __VMM_BLOCKPART_H_

#include <block/vmm_block_device.h>
#include <vmm_limits.h>

/** @brief 块设备分区管理器模块初始化优先级（低于块设备类一个级别） */
#define VMM_BLOCKPART_IPRIORITY (VMM_BLOCK_DEVICE_CLASS_IPRIORITY + 1)

/**
 * @brief 块设备分区管理器
 *
 * 每种分区格式注册一个管理器。对没有父设备的原始块设备，分区线程按
 * 链表顺序调用各管理器的 parse_part，直到某个管理器成功解析；设备
 * 注销时按 part_manager_sign 找到对应管理器并调用 cleanup_part。
 */
struct vmm_block_partition_manager {
    double_list_t head;                      /**< 挂入全局管理器链表的节点 */
    uint32_t      sign;                      /**< 分区格式标识，在管理器之间唯一，解析成功后写入块设备 */
    char          name[VMM_FIELD_NAME_SIZE]; /**< 管理器名称 */
    /**
     * @brief 分区解析回调
     *
     * 参数为待解析的原始块设备（parent 为 NULL）。由 "partd" 线程在
     * 块设备注册或分区模块初始化时调用，调用时未持有管理器链表锁；
     * 返回 0 表示已识别并创建分区，非 0 表示本管理器不识别，继续尝试
     * 下一个管理器。
     */
    int (*parse_part)(vmm_block_device_t *block_device);
    /**
     * @brief 分区清理回调
     *
     * 参数为即将注销的块设备。仅对 parent 为 NULL 且 part_manager_sign
     * 与本管理器 sign 相同的设备调用，调用时未持有管理器链表锁；用于
     * 释放解析阶段分配的私有资源，子设备由块设备框架负责注销。
     */
    void (*cleanup_part)(vmm_block_device_t *block_device);
};

/**
 * @brief 获取分区管理器的块设备私有上下文
 *
 * @param block_device 块设备结构体指针
 * @return block_device->part_manager_private；block_device 为 NULL 时返回 NULL
 */
static inline void *vmm_block_partition_manager_get_private(vmm_block_device_t *block_device)
{
    return (block_device) ? block_device->part_manager_private : NULL;
}

/**
 * @brief 设置分区管理器的块设备私有上下文
 *
 * @param block_device 块设备结构体指针；为 NULL 时忽略
 * @param private 私有上下文指针
 */
static inline void vmm_block_partition_manager_set_private(vmm_block_device_t *block_device, void *private)
{
    if (block_device) {
        block_device->part_manager_private = private;
    }
}

/**
 * @brief 注册分区管理器
 *
 * 要求 sign 不与已注册管理器重复。注册成功后会唤醒分区线程重新尝试
 * 此前因缺少可用管理器而未解析的块设备。
 *
 * @param mngr 管理器结构体指针
 * @return 成功返回 VMM_OK；mngr 为 NULL 或 sign 已存在返回 VMM_ERR_FAIL
 */
int vmm_block_partition_manager_register(struct vmm_block_partition_manager *mngr);

/**
 * @brief 注销分区管理器
 *
 * 按 sign 在全局链表中查找并摘除管理器，不清理已解析分区。
 *
 * @param mngr 管理器结构体指针
 * @return 成功返回 VMM_OK；mngr 为 NULL 或全局管理器链表为空返回
 *         VMM_ERR_FAIL；未找到相同 sign 的管理器返回 VMM_ERR_NOTAVAIL
 */
int vmm_block_partition_manager_unregister(struct vmm_block_partition_manager *mngr);

/**
 * @brief 按索引获取分区管理器
 *
 * @param num 管理器索引（从 0 开始）
 * @return 找到返回分区管理器指针；num 为负数或超出范围返回 NULL
 */
struct vmm_block_partition_manager *vmm_block_partition_manager_get(int num);

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










uint32_t vmm_block_partition_manager_count(void);

#endif /* __VMM_BLOCKPART_H_ */
