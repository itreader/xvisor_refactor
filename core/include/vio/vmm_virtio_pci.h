/**
 * Copyright (c) 2014 Himanshu Chauhan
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
 * @file vmm_virtio_pci.h
 * @author Himanshu Chauhan <hschauhan@nulltrace.org>
 * @brief VirtIO PCI 传输层寄存器与配置定义
 *
 * @details 定义传统（legacy）VirtIO PCI 设备的 I/O BAR 寄存器偏移、
 *          寄存器映像结构和中断标志，取自 Linux 的 linux/virtio_pci.h。
 *          设备特定配置空间从偏移 20 开始，其内容由各设备模拟器解释。
 */

#ifndef __VMM_VIRTIO_PCI_H__
#define __VMM_VIRTIO_PCI_H__

/* 取自 Linux 的 linux/virtio_pci.h */

/** @name 传统 VirtIO PCI 寄存器偏移（相对于 I/O BAR 基址，单位字节）
 * @{
 */
/** @brief 主机支持的特性位掩码低 32 位（32 位只读） */
#define VMM_VIRTIO_PCI_HOST_FEATURES       0

/** @brief 客户机激活的特性位掩码（32 位读写） */
#define VMM_VIRTIO_PCI_GUEST_FEATURES      4

/** @brief 当前选中队列的页帧号（32 位读写） */
#define VMM_VIRTIO_PCI_QUEUE_PFN           8

/** @brief 当前选中队列的最大大小（16 位只读） */
#define VMM_VIRTIO_PCI_QUEUE_NUM           12

/** @brief 队列选择器（16 位读写） */
#define VMM_VIRTIO_PCI_QUEUE_SEL           14

/** @brief 队列通知寄存器，写入队列编号（16 位只写） */
#define VMM_VIRTIO_PCI_QUEUE_NOTIFY        16

/** @brief 设备状态寄存器（8 位读写，VMM_VIRTIO_CONFIG_S_*） */
#define VMM_VIRTIO_PCI_STATUS              18

/** @brief 中断状态寄存器（8 位只读），读取时清除 ISR 状态 */
#define VMM_VIRTIO_PCI_ISR                 19
/** @} */

/** @brief 传统寄存器区域大小（字节），即 ISR 寄存器之前的 19 字节 */
#define VMM_VIRTIO_PCI_REGION_SIZE         (VMM_VIRTIO_PCI_ISR)

/** @brief 设备特定配置空间起始偏移 */
#define VMM_VIRTIO_PCI_CONFIG              (20)

/** @brief QUEUE_PFN 与队列物理地址之间的移位数：pfn << 12 得到物理地址（4 KiB 页） */
#define VMM_VIRTIO_PCI_QUEUE_ADDR_SHIFT    12

/** @brief 历史遗留设备标志：标记客户机的 bus-master 缺陷变通方案（当前未引用） */
#define VMM_VIRTIO_PCI_FLAG_BUS_MASTER_BUG (1 << 0)

/** @name 传统 VirtIO PCI 中断状态位（ISR 寄存器）
 * @{
 */
/** @brief 虚拟队列中断 */
#define VMM_VIRTIO_PCI_INT_VRING           (1 << 0)
/** @brief 配置空间变更中断 */
#define VMM_VIRTIO_PCI_INT_CONFIG          (1 << 1)
/** @} */

/** @name VirtIO PCI 传输层容量参数
 * @{
 */
/** @brief QUEUE_SEL 与 QUEUE_NOTIFY 接受的队列编号上限（不含），模拟器用其做范围检查 */
#define VMM_VIRTIO_PCI_QUEUE_MAX           64
/** @brief 预留的最大虚拟队列数（当前实现未引用） */
#define VMM_VIRTIO_PCI_MAX_VQ              3
/** @brief 预留的最大配置队列数（当前实现未引用） */
#define VMM_VIRTIO_PCI_MAX_CONFIG          1
/** @brief VirtIO PCI I/O 空间大小（字节，等于寄存器区域大小） */
#define VMM_VIRTIO_PCI_IO_SIZE             VMM_VIRTIO_PCI_REGION_SIZE
/** @brief 队列页大小（4 KiB，由 QUEUE_ADDR_SHIFT 决定） */
#define VMM_VIRTIO_PCI_PAGE_SIZE           (0x1UL << VMM_VIRTIO_PCI_QUEUE_ADDR_SHIFT)
/** @} */

/**
 * @brief VirtIO PCI 寄存器映像
 *
 * @details 字段顺序与偏移 0x00..0x13 的传统寄存器一一对应，结构按
 *          1 字节对齐打包；设备特定配置不在本结构中。
 */
struct vmm_virtio_pci_config {
    uint32_t host_features;   /**< 偏移 0x00：主机特性低 32 位（只读） */
    uint32_t guest_features;  /**< 偏移 0x04：客户机激活的特性（读写） */
    uint32_t queue_pfn;       /**< 偏移 0x08：当前队列页帧号（读写） */
    uint16_t queue_num;       /**< 偏移 0x0c：当前队列最大大小（16 位只读） */
    uint16_t queue_sel;       /**< 偏移 0x0e：队列选择器（16 位读写） */
    uint16_t queue_notify;    /**< 偏移 0x10：队列通知（16 位只写） */
    uint8_t  status;          /**< 偏移 0x12：设备状态（VMM_VIRTIO_CONFIG_S_*） */
    uint8_t  interrupt_state; /**< 偏移 0x13：中断状态（VMM_VIRTIO_PCI_INT_*，只读） */
} __attribute__((packed));

/** @brief 传统配置布局类型：普通 I/O BAR */
#define VMM_VIRTIO_PCI_O_CONFIG 0
/** @brief 传统配置布局类型：MSI-X 配置空间 */
#define VMM_VIRTIO_PCI_O_MSIX   1

#endif /* __VMM_VIRTIO_PCI_H__ */
