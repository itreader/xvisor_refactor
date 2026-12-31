/**
 * @file pci-dma.h
 * @brief PCI DMA 映射兼容宏定义
 *
 * 将 PCI DMA 映射接口重定向到通用 DMA 映射 API，
 * 提供向后兼容的宏定义。
 */

#ifndef _LINUX_PCI_DMA_H
#define _LINUX_PCI_DMA_H

/** @brief 声明 PCI 设备 DMA 解映射地址字段 */
#define DECLARE_PCI_UNMAP_ADDR(ADDR_NAME) DEFINE_DMA_UNMAP_ADDR(ADDR_NAME);
/** @brief 声明 PCI 设备 DMA 解映射长度字段 */
#define DECLARE_PCI_UNMAP_LEN(LEN_NAME)   DEFINE_DMA_UNMAP_LEN(LEN_NAME);
/** @brief 获取 PCI DMA 解映射地址 */
#define pci_unmap_addr                    dma_unmap_addr
/** @brief 设置 PCI DMA 解映射地址 */
#define pci_unmap_addr_set                dma_unmap_addr_set
/** @brief 获取 PCI DMA 解映射长度 */
#define pci_unmap_len                     dma_unmap_len
/** @brief 设置 PCI DMA 解映射长度 */
#define pci_unmap_len_set                 dma_unmap_len_set

#endif
