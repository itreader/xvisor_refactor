/**
 * @file drivers/include/linux/dma-mapping.h
 * @brief 中文简要说明
 */

#ifndef _LINUX_DMA_MAPPING_H
#define _LINUX_DMA_MAPPING_H

#include <libs/bitops.h>
#include <vmm_device_driver.h>

#define dma_get_mask vmm_dma_get_mask
#define dma_set_mask vmm_dma_set_mask

/**
 * an enum dma_attr represents an attribute associated with a DMA
 * mapping. The semantics of each attribute should be defined in
 * Documentation/DMA-attributes.txt.
 */
enum dma_attr {
    DMA_ATTR_WRITE_BARRIER,
    DMA_ATTR_WEAK_ORDERING,
    DMA_ATTR_WRITE_COMBINE,
    DMA_ATTR_NON_CONSISTENT,
    DMA_ATTR_NO_KERNEL_MAPPING,
    DMA_ATTR_SKIP_CPU_SYNC,
    DMA_ATTR_FORCE_CONTIGUOUS,
    DMA_ATTR_MAX,
};

#define __DMA_ATTRS_LONGS BITS_TO_LONGS(DMA_ATTR_MAX)

/**
 * struct dma_attrs - an opaque container for DMA attributes
 * flags - bitmask representing a collection of enum dma_attr
 */
struct dma_attrs {
    uint64_t flags[__DMA_ATTRS_LONGS];
};

/**
 * @brief 设置设备 DMA 段边界掩码
 *
 * @note 空桩：参数全部忽略，恒返回成功，段边界约束因此不会生效。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] dev  目标设备，本实现未使用
 * @param[in] mask 段边界掩码，本实现未使用
 * @return 恒为 0
 */
static inline int dma_set_seg_boundary(struct device *dev, uint64_t mask)
{
    return 0;
}

/**
 * @brief 设置设备单个 DMA 段的最大长度
 *
 * @note 空桩：恒返回 0；Linux 约定返回 0 表示失败并把错误码写进设备，
 *       这里与 `dma_set_seg_boundary()` 一样只是形式上接受调用。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] dev  目标设备，本实现未使用
 * @param[in] size 最大段长度，本实现未使用
 * @return 恒为 0
 */
static inline uint32_t dma_set_max_seg_size(struct device *dev, uint32_t size)
{
    return 0;
}

#define dma_alloc_coherent(d, s, h, f)            dma_alloc_attrs(d, s, h, f, NULL)
#define dma_alloc_attrs(d, s, h, f, a)            vmm_dma_zalloc_phy(s, h)
#define dma_free_coherent(d, s, c, h)             dma_free_attrs(d, s, c, h, NULL)
#define dma_free_attrs(d, s, c, h, a)             vmm_dma_free(c)

#define dma_map_single(d, a, s, r)                dma_map_single_attrs(d, a, s, r, NULL)
#define dma_map_single_attrs(d, a, s, r, attrs)   vmm_dma_map((virtual_addr_t)a, s, r)

#define dma_unmap_single(d, a, s, r)              dma_unmap_single_attrs(d, a, s, r, NULL)
#define dma_unmap_single_attrs(d, a, s, r, attrs) vmm_dma_unmap((physical_addr_t)a, s, r)

#define dma_data_direction                        vmm_dma_direction

typedef void (*sync_fct)(virtual_addr_t start, virtual_addr_t end, enum dma_data_direction dir);

/**
 * @brief 按页对齐区间执行单向 DMA 同步
 *
 * 先把 DMA 句柄换算成虚拟地址并对齐到页首，再把区间上界按页向上取整，
 * 最后把该区间交给传入的同步回调。`dma_sync_single_for_cpu()` 与
 * `dma_sync_single_for_device()` 两个宏只是用不同回调调用本函数，
 * 注意宏把设备形参 `d` 丢掉了、句柄才是真正起点。
 *
 * @param[in] handle DMA 句柄（物理地址）
 * @param[in] size   同步长度，按页向上取整
 * @param[in] dir    数据方向，原样透传给回调
 * @param[in] fct    实际执行同步的回调
 */
static inline void dma_sync_single(dma_addr_t handle, size_t size, enum dma_data_direction dir, sync_fct fct)
{
    virtual_addr_t start = 0;
    virtual_addr_t end   = 0;

    start                = VMM_PAGE_ADDR(vmm_dma_physicalAddr_to_virtualAddr(handle));
    end                  = VMM_PFN_PHYS(VMM_PFN_UP(start + size));
    fct(start, end, dir);
}

#define dma_sync_single_for_device(d, a, s, r) dma_sync_single(a, s, r, vmm_dma_sync_for_device)

#define dma_sync_single_for_cpu(d, a, s, r)    dma_sync_single(a, s, r, vmm_dma_sync_for_cpu)

/**
 * @brief 判断 DMA 地址是否为映射失败
 *
 * @note 仅以"句柄为 0"判失败，与 `vmm_dma_map()` 的失败约定耦合；
 *       物理地址 0 被视为无效，设备形参未使用。属代码现状，本批仅登记不改。
 *
 * @param[in] dev      目标设备，本实现未使用
 * @param[in] dma_addr 待检查的 DMA 句柄
 * @return 句柄为 0 返回真（表示出错），否则返回 0
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline int dma_mapping_error(struct device *dev, dma_addr_t dma_addr)
{
    return !dma_addr;
}

#endif
