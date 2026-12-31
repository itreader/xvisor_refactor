/**
 * @file pci-dma-compat.h
 * @brief PCI DMA 兼容层接口
 *
 * 提供 PCI DMA 内存分配的兼容接口，将传统的 PCI DMA API
 * 映射到 xvisor 的内存分配机制。
 */

#ifndef __LINUX_PCI_DMA_COMPAT_H
#define __LINUX_PCI_DMA_COMPAT_H

#include <asm/io.h>
#include <vmm_heap.h>
#include <vmm_types.h>

/** @brief DMA 地址类型，映射到物理地址 */
typedef physical_addr_t dma_addr_t;
struct pci_dev;

/**
 * @brief 分配 DMA 一致性内存
 *
 * 分配一块在 DMA 操作中保证缓存一致性的内存区域，
 * 并返回其虚拟地址和 DMA 物理地址。
 *
 * @param hwdev      PCI 设备 (当前未使用，保留兼容)
 * @param size       要分配的内存大小 (字节)
 * @param dma_handle 输出参数，返回 DMA 物理地址
 * @return 成功返回虚拟地址指针，失败返回 NULL
 */
static inline void *pci_alloc_consistent(struct pci_dev *hwdev, size_t size, dma_addr_t *dma_handle)
{
    void *ptr = vmm_dma_malloc(size);

    if (!ptr) {
        return NULL;
    }

    *dma_handle = (dma_addr_t)virt_to_phys((virtual_addr_t)ptr);

    return ptr;
}

/**
 * @brief 释放 DMA 一致性内存
 *
 * 释放之前由 pci_alloc_consistent 分配的内存区域。
 *
 * @param hwdev      PCI 设备 (当前未使用，保留兼容)
 * @param size       内存大小 (字节)
 * @param vaddr      之前分配的虚拟地址
 * @param dma_handle 之前返回的 DMA 地址
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline void pci_free_consistent(struct pci_dev *hwdev, size_t size, void *vaddr, dma_addr_t dma_handle)
{
    vmm_dma_free(vaddr);
}

#endif /* __LINUX_PCI_DMA_COMPAT_H */
