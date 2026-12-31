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
 * @file vmm_virtio_config.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief VirtIO 通用设备状态与特性位定义
 *
 * @details 定义设备状态寄存器的状态位（VMM_VIRTIO_CONFIG_S_*）和通用的
 *          特性位（VMM_VIRTIO_F_*），以及传输层保留的特性位范围。设备
 *          特定特性位（块设备、网络等）定义在各自的头文件中。
 */
#ifndef __VMM_VIRTIO_CONFIG_H__
#define __VMM_VIRTIO_CONFIG_H__

/** @name 设备状态位（客户机写入状态寄存器，用于报告初始化进度）
 * @{
 */
#define VMM_VIRTIO_CONFIG_S_ACKNOWLEDGE 1 /**< 客户机已看到设备并已处理通用配置字段 */
#define VMM_VIRTIO_CONFIG_S_DRIVER      2 /**< 客户机已找到匹配的驱动 */
#define VMM_VIRTIO_CONFIG_S_DRIVER_OK   4 /**< 驱动已完成自身配置，可以开始处理请求 */
#define VMM_VIRTIO_CONFIG_S_FEATURES_OK 8 /**< 驱动已完成特性协商 */
#define VMM_VIRTIO_CONFIG_S_NEEDS_RESET 0x40 /**< 设备进入无效状态，驱动必须复位设备 */
#define VMM_VIRTIO_CONFIG_S_FAILED      0x80 /**< 驱动已放弃该设备 */
/** @} */

/** @name 传输层保留的特性位范围
 * @{
 */
#define VMM_VIRTIO_TRANSPORT_F_START    28 /**< 传输层特性位起始编号（含） */
#define VMM_VIRTIO_TRANSPORT_F_END      34 /**< 传输层特性位结束编号（不含），即 28..33 */
/** @} */

#ifndef VMM_VIRTIO_CONFIG_NO_LEGACY
/** @name 传统（legacy）通用特性位
 * @{
 */
#define VMM_VIRTIO_F_NOTIFY_ON_EMPTY 24 /**< 即使驱动已抑制通知，环耗尽时设备仍通知驱动 */
#define VMM_VIRTIO_F_ANY_LAYOUT      27 /**< 设备可以处理任意描述符布局 */
/** @} */
#endif /* VIRTIO_CONFIG_NO_LEGACY */

/** @name 现代（v1.0 及以后）通用特性位
 * @{
 */
#define VMM_VIRTIO_F_VERSION_1      32 /**< 设备符合 VirtIO 1.0 规范 */
#define VMM_VIRTIO_F_IOMMU_PLATFORM 33 /**< 置位表示设备通过平台 IOMMU 访问内存；
                                            清零表示设备具有 IOMMU bypass quirk
                                            （极性与多数特性相反） */
/** @} */

#endif /* __VMM_VIRTIO_CONFIG_H__ */
