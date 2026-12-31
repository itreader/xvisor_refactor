/**
 * Copyright (c) 2017 Pranav Sawargaonkar.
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
 * @file vmm_virtio_ids.h
 * @author Pranav Sawargaonkar (pranav.sawargaonkar@gmail.com)
 * @brief VirtIO 设备 ID 定义
 *
 * @details 设备 ID 由传输层从设备树读取并写入 VirtIO 设备实例的
 *          id.type，模拟器通过 id_table 按该值匹配设备；数值取自
 *          VirtIO 规范，0 保留为 id_table 的结束标记。
 */
#ifndef __VMM_VIRTIO_IDS_H__
#define __VMM_VIRTIO_IDS_H__

/**
 * @brief VirtIO 设备类型 ID
 */
enum vmm_virtio_id {
    VMM_VIRTIO_ID_UNKNOWN      = 0,  /**< 未知/保留；id_table 中用 0 表示表结束 */
    VMM_VIRTIO_ID_NET          = 1,  /**< 网络设备 */
    VMM_VIRTIO_ID_BLOCK        = 2,  /**< 块设备 */
    VMM_VIRTIO_ID_CONSOLE      = 3,  /**< 控制台设备 */
    VMM_VIRTIO_ID_RNG          = 4,  /**< 随机数/熵源设备 */
    VMM_VIRTIO_ID_BALLOON      = 5,  /**< 内存气球设备（传统 ID） */
    VMM_VIRTIO_ID_IO_MEMORY    = 6,  /**< ioMemory 共享内存设备 */
    VMM_VIRTIO_ID_RPMSG        = 7,  /**< 远程处理器消息（rpmsg）设备 */
    VMM_VIRTIO_ID_SCSI         = 8,  /**< SCSI 主机设备 */
    VMM_VIRTIO_ID_9P           = 9,  /**< 9P 传输设备 */
    VMM_VIRTIO_ID_MAC_VLAN     = 10, /**< mac80211 无线局域网设备（规范名为 MAC80211_WLAN，
                                          宏名沿用历史拼写） */
    VMM_VIRTIO_ID_RPROC_SERIAL = 11, /**< 远程处理器串口设备 */
    VMM_VIRTIO_ID_CAIF         = 12, /**< virtio CAIF 设备 */
    VMM_VIRTIO_ID_BALLOON_NEW  = 13, /**< 内存气球设备（新式编号，与 5 的传统编号并存） */
    VMM_VIRTIO_ID_GPU          = 16, /**< GPU 设备 */
    VMM_VIRTIO_ID_TIMER        = 17, /**< 定时器/时钟设备 */
    VMM_VIRTIO_ID_INPUT        = 18, /**< 输入设备 */
};

/** @brief 通配设备/厂商 ID，在驱动侧 id_table 中匹配任意设备 */
#define VMM_VIRTIO_ID_ANY 0xffffffff

#endif /* __VMM_VIRTIO_IDS_H__ */
