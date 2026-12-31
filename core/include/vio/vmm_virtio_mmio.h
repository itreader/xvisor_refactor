/**
 * Copyright (c) 2013 Pranav Sawargaonkar.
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
 * @file vmm_virtio_mmio.h
 * @author Pranav Sawargaonkar (pranav.sawargaonkar@gmail.com)
 * @brief VirtIO MMIO 传输层寄存器定义
 *
 * @details 定义 VirtIO MMIO 设备的控制寄存器偏移、寄存器映像结构和
 *          中断标志，寄存器布局取自 Linux 的 virtio_mmio.h。偏移
 *          0x000..0x073 由 vmm_virtio_mmio_config 描述，0x100 起为设备
 *          特定配置空间；模拟器当前按传统版本 1 实现。
 */

#ifndef __VMM_VIRTIO_MMIO_H__
#define __VMM_VIRTIO_MMIO_H__

/*
 * 控制寄存器 --> 复制自 Linux 的 virtio_mmio.h
 */

/** @name 设备标识寄存器
 * @{
 */
/** @brief 魔数值，读取结果应为 "virt"（小端读取为 0x74726976），只读 */
#define VMM_VIRTIO_MMIO_MAGIC_VALUE         0x000

/** @brief 设备版本号，只读；本实现为 1（传统 MMIO） */
#define VMM_VIRTIO_MMIO_VERSION             0x004

/** @brief 设备类型 ID（VMM_VIRTIO_ID_*），只读 */
#define VMM_VIRTIO_MMIO_DEVICE_ID           0x008

/** @brief 厂商 ID，只读；本实现为 0x52535658（ASCII "XVSR"） */
#define VMM_VIRTIO_MMIO_VENDOR_ID           0x00c
/** @} */

/** @name 特性位寄存器
 * @{
 */
/** @brief 主机（设备）支持的特性位，按 HOST_FEATURES_SEL 选择低/高 32 位，只读 */
#define VMM_VIRTIO_MMIO_HOST_FEATURES       0x010
/** @brief VMM_VIRTIO_MMIO_HOST_FEATURES 的规范别名 */
#define VMM_VIRTIO_MMIO_DEVICE_FEATURES     VMM_VIRTIO_MMIO_HOST_FEATURES

/** @brief 主机特性页选择：0 选择低 32 位，1 选择高 32 位，只写 */
#define VMM_VIRTIO_MMIO_HOST_FEATURES_SEL   0x014
/** @brief VMM_VIRTIO_MMIO_HOST_FEATURES_SEL 的规范别名 */
#define VMM_VIRTIO_MMIO_DEVICE_FEATURES_SEL VMM_VIRTIO_MMIO_HOST_FEATURES_SEL

/** @brief 客户机（驱动）激活的特性位，按 GUEST_FEATURES_SEL 选择低/高 32 位，只写 */
#define VMM_VIRTIO_MMIO_GUEST_FEATURES      0x020
/** @brief VMM_VIRTIO_MMIO_GUEST_FEATURES 的规范别名 */
#define VMM_VIRTIO_MMIO_DRIVER_FEATURES     VMM_VIRTIO_MMIO_GUEST_FEATURES

/** @brief 客户机特性页选择：0 选择低 32 位，1 选择高 32 位，只写 */
#define VMM_VIRTIO_MMIO_GUEST_FEATURES_SEL  0x024
/** @brief VMM_VIRTIO_MMIO_GUEST_FEATURES_SEL 的规范别名 */
#define VMM_VIRTIO_MMIO_DRIVER_FEATURES_SEL VMM_VIRTIO_MMIO_GUEST_FEATURES_SEL
/** @} */

/** @name 队列配置寄存器（传统版本 1）
 * @{
 */
/** @brief 客户机内存页大小（字节），只写 */
#define VMM_VIRTIO_MMIO_GUEST_PAGE_SIZE     0x028

/** @brief 队列选择器，只写 */
#define VMM_VIRTIO_MMIO_QUEUE_SEL           0x030

/** @brief 当前选中队列支持的最大描述符数，只读 */
#define VMM_VIRTIO_MMIO_QUEUE_NUM_MAX       0x034

/** @brief 当前选中队列的描述符数量，只写 */
#define VMM_VIRTIO_MMIO_QUEUE_NUM           0x038

/** @brief 当前选中队列的已用环对齐值（字节），只写 */
#define VMM_VIRTIO_MMIO_QUEUE_ALIGN         0x03c

/** @brief 当前选中队列的页帧号，读写 */
#define VMM_VIRTIO_MMIO_QUEUE_PFN           0x040
/** @} */

/** @brief 当前选中队列的就绪位，读写；本模拟器未实现该寄存器（版本 2 及以后） */
#define VMM_VIRTIO_MMIO_QUEUE_READY         0x044

/** @name 通知、中断与状态寄存器
 * @{
 */
/** @brief 队列通知寄存器，写入队列索引以通知设备，只写 */
#define VMM_VIRTIO_MMIO_QUEUE_NOTIFY        0x050

/** @brief 中断状态寄存器，只读；位定义见 VMM_VIRTIO_MMIO_INT_* */
#define VMM_VIRTIO_MMIO_INTERRUPT_STATUS    0x060

/** @brief 中断确认寄存器，写入位掩码清除对应中断状态，只写 */
#define VMM_VIRTIO_MMIO_INTERRUPT_ACK       0x064

/** @brief 设备状态寄存器（VMM_VIRTIO_CONFIG_S_*），读写 */
#define VMM_VIRTIO_MMIO_STATUS              0x070
/** @} */

/** @name 队列地址寄存器（版本 2 及以后）
 * @{
 */
/** @brief 队列描述符表地址低 32 位，读写 */
#define VMM_VIRTIO_MMIO_QUEUE_DESC_LOW      0x080
/** @brief 队列描述符表地址高 32 位，读写 */
#define VMM_VIRTIO_MMIO_QUEUE_DESC_HIGH     0x084

/** @brief 队列可用环地址低 32 位，读写 */
#define VMM_VIRTIO_MMIO_QUEUE_AVAIL_LOW     0x090
/** @brief 队列可用环地址高 32 位，读写 */
#define VMM_VIRTIO_MMIO_QUEUE_AVAIL_HIGH    0x094

/** @brief 队列已用环地址低 32 位，读写 */
#define VMM_VIRTIO_MMIO_QUEUE_USED_LOW      0x0a0
/** @brief 队列已用环地址高 32 位，读写 */
#define VMM_VIRTIO_MMIO_QUEUE_USED_HIGH     0x0a4
/** @} */

/** @name 配置空间
 * @{
 */
/** @brief 配置空间原子性版本号，只读；设备配置变化时递增 */
#define VMM_VIRTIO_MMIO_CONFIG_GENERATION   0x0fc

/** @brief 设备特定配置空间起始偏移，读写；内容由各设备模拟器解释 */
#define VMM_VIRTIO_MMIO_CONFIG              0x100
/** @} */

/** @name VirtIO MMIO 中断状态位
 * @{
 */
/** @brief 虚拟队列中断 */
#define VMM_VIRTIO_MMIO_INT_VRING           (1 << 0)
/** @brief 配置空间变更中断 */
#define VMM_VIRTIO_MMIO_INT_CONFIG          (1 << 1)
/** @} */

/** @name VirtIO MMIO 传输层容量参数
 * @{
 */
/** @brief 预留的最大虚拟队列数（当前实现未引用） */
#define VMM_VIRTIO_MMIO_MAX_VQ              3
/** @brief 预留的最大配置队列数（当前实现未引用） */
#define VMM_VIRTIO_MMIO_MAX_CONFIG          1
/** @brief MMIO 寄存器区域参考大小（0x200 字节）；当前实现未引用，
 *         实际区域大小由设备树 reg 属性指定 */
#define VMM_VIRTIO_MMIO_IO_SIZE             0x200
/** @} */

/**
 * @brief VirtIO MMIO 寄存器映像（偏移 0x000..0x073）
 *
 * @details 字段顺序与 MMIO 控制寄存器偏移一一对应，结构按 1 字节
 *          对齐打包。部分字段只作为寄存器映像存在，模拟器可能直接
 *          访问模拟器状态而不使用这里的缓存值。
 */
struct vmm_virtio_mmio_config {
    char     magic[4];        /**< 偏移 0x000：魔数 "virt" */
    uint32_t version;         /**< 偏移 0x004：设备版本号 */
    uint32_t device_id;       /**< 偏移 0x008：设备类型 ID（VMM_VIRTIO_ID_*） */
    uint32_t vendor_id;       /**< 偏移 0x00c：厂商 ID */
    uint32_t host_features;   /**< 偏移 0x010：主机特性低 32 位（模拟器未使用该缓存） */
    uint32_t host_features_sel; /**< 偏移 0x014：主机特性页选择（0 低 32 位，1 高 32 位） */
    uint32_t reserved_1[2];   /**< 偏移 0x018..0x01f：保留 */
    uint32_t guest_features;  /**< 偏移 0x020：客户机特性低 32 位（模拟器未使用该缓存） */
    uint32_t guest_features_sel; /**< 偏移 0x024：客户机特性页选择 */
    uint32_t guest_page_size; /**< 偏移 0x028：客户机页大小（字节，版本 1） */
    uint32_t reserved_2;      /**< 偏移 0x02c：保留 */
    uint32_t queue_sel;       /**< 偏移 0x030：当前选中的队列索引 */
    uint32_t queue_num_max;   /**< 偏移 0x034：当前队列最大描述符数（只读） */
    uint32_t queue_num;       /**< 偏移 0x038：当前队列描述符数 */
    uint32_t queue_align;     /**< 偏移 0x03c：已用环对齐值（字节） */
    uint32_t queue_pfn;       /**< 偏移 0x040：队列页帧号（版本 1） */
    uint32_t reserved_3[3];   /**< 偏移 0x044..0x04f：保留（含版本 2 的 QUEUE_READY） */
    uint32_t queue_notify;    /**< 偏移 0x050：队列通知值（队列索引） */
    uint32_t reserved_4[3];   /**< 偏移 0x054..0x05f：保留 */
    uint32_t interrupt_state; /**< 偏移 0x060：中断状态（VMM_VIRTIO_MMIO_INT_*） */
    uint32_t interrupt_ack;   /**< 偏移 0x064：中断确认位掩码 */
    uint32_t reserved_5[2];   /**< 偏移 0x068..0x06f：保留 */
    uint32_t status;          /**< 偏移 0x070：设备状态（VMM_VIRTIO_CONFIG_S_*） */
} __attribute__((packed));

#endif /* __VMM_VIRTIO_MMIO_H__ */
