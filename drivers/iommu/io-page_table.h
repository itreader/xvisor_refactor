/**
 * Copyright (c) 2016 Anup Patel.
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
 * @file io-page_table.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Linux-like generic page table allocator for IOMMUs.
 *
 * The source has been largely adapted from Linux
 * drivers/iommu/io-page_table.h
 *
 * The original code is licensed under the GPL.
 */

#ifndef __IO_PGTABLE_H__
#define __IO_PGTABLE_H__

#include <libs/bitops.h>
#include <vmm_macros.h>
#include <vmm_types.h>

/*
 * Public API for use by IOMMU drivers
 */
enum io_page_table_fmt {
    ARM_32_LPAE_S1,
    ARM_32_LPAE_S2,
    ARM_64_LPAE_S1,
    ARM_64_LPAE_S2,
    ARM_V7S,
    IO_PGTABLE_NUM_FMTS,
};

/**
 * @brief IOMMU 驱动提供给页表分配器的 TLB 管理回调集合
 *
 * 成员说明：
 * - tlb_flush_all：同步失效整个 TLB 上下文；
 * - tlb_add_flush：为一段虚拟地址范围登记一次 TLB 失效；
 * - tlb_sync：确保已登记的失效生效，并使相应的页表更新对 IOMMU 可见。
 *
 * @note 这些回调都可能在原子上下文中被调用，因此不得阻塞。
 */
struct iommu_gather_ops {
    void (*tlb_flush_all)(void *cookie);
    void (*tlb_add_flush)(physical_addr_t iova, size_t size, size_t granule, bool leaf, void *cookie);
    void (*tlb_sync)(void *cookie);
};

/**
 * @brief 一组页表的配置数据
 *
 * 成员说明：
 * - quirks：需要底层页表分配器特殊处理的硬件 quirk 位图；
 * - pgsize_bitmap：这组页表支持的页大小位图；
 * - ias：输入地址（IOVA）位宽，单位为位；
 * - oas：输出地址（物理地址）位宽，单位为位；
 * - tlb：本组页表使用的 TLB 管理回调；
 * - iommu_dev：代表页表遍历器 DMA 配置的设备；
 * - arm_lpae_s1_cfg / arm_lpae_s2_cfg / arm_v7s_cfg：各格式私有的底层寄存器配置。
 */
struct io_page_table_cfg {
    /*
     * IO_PGTABLE_QUIRK_ARM_NS: (ARM formats) Set NS and NSTABLE bits in
     *  stage 1 PTEs, for hardware which insists on validating them
     *  even in non-secure state where they should normally be ignored.
     *
     * IO_PGTABLE_QUIRK_NO_PERMS: Ignore the IOMMU_READ, IOMMU_WRITE and
     *  IOMMU_NOEXEC flags and map everything with full access, for
     *  hardware which does not implement the permissions of a given
     *  format, and/or requires some format-specific default value.
     *
     * IO_PGTABLE_QUIRK_TLBI_ON_MAP: If the format forbids caching invalid
     *  (unmapped) entries but the hardware might do so anyway, perform
     *  TLB maintenance when mapping as well as when unmapping.
     *
     * IO_PGTABLE_QUIRK_ARM_MTK_4GB: (ARM v7s format) Set bit 9 in all
     *  PTEs, for Mediatek IOMMUs which treat it as a 33rd address bit
     *  when the SoC is in "4GB mode" and they can only access the high
     *  remap of DRAM (0x1_00000000 to 0x1_ffffffff).
     */
#define IO_PGTABLE_QUIRK_ARM_NS      BIT(0)
#define IO_PGTABLE_QUIRK_NO_PERMS    BIT(1)
#define IO_PGTABLE_QUIRK_TLBI_ON_MAP BIT(2)
#define IO_PGTABLE_QUIRK_ARM_MTK_4GB BIT(3)
#define IO_PGTABLE_QUIRK_NO_DMA      BIT(4)
    uint64_t                       quirks;
    uint64_t                       pgsize_bitmap;
    uint32_t                       ias;
    uint32_t                       oas;
    const struct iommu_gather_ops *tlb;

    /* Low-level data specific to the table format */
    union {
        struct {
            uint64_t ttbr[2];
            uint64_t tcr;
            uint64_t mair[2];
        } arm_lpae_s1_cfg;

        struct {
            uint64_t vttbr;
            uint64_t vtcr;
        } arm_lpae_s2_cfg;

        struct {
            uint32_t ttbr[2];
            uint32_t tcr;
            uint32_t nmrr;
            uint32_t prrr;
        } arm_v7s_cfg;
    };
};

/**
 * @brief IOMMU 驱动使用的页表操作接口
 *
 * 成员说明：
 * - map：映射一段物理连续内存；
 * - unmap：解除一段物理连续内存的映射；
 * - iova_to_phys：把 IOVA 翻译为物理地址。
 *
 * 这些回调与 iommu_ops 中的同名成员一一对应。
 */
struct io_page_table_ops {
    int (*map)(struct io_page_table_ops *ops, physical_addr_t iova, physical_addr_t paddr, size_t size, int prot);
    int (*unmap)(struct io_page_table_ops *ops, physical_addr_t iova, size_t size);
    physical_addr_t (*iova_to_phys)(struct io_page_table_ops *ops, physical_addr_t iova);
};

/**
 * @brief 为 IOMMU 驱动分配一套页表
 *
 * @param[in] fmt 页表格式
 * @param[in,out] cfg 页表配置；其中的 pgsize_bitmap 等字段可能被限制为分配器
 *                    实际支持的取值
 * @param[in] cookie IOMMU 驱动提供的不透明标记，会原样传给 cfg->tlb 中的回调
 *
 * @return 成功返回页表操作集指针；失败返回 NULL
 */
struct io_page_table_ops *alloc_io_page_table_ops(enum io_page_table_fmt fmt, struct io_page_table_cfg *cfg, void *cookie);

/**
 * @brief 释放一套页表
 *
 * @param[in] ops alloc_io_page_table_ops 返回的操作集，可为 NULL
 *
 * @note 调用者必须保证页表已不再被硬件使用，但 TLB 中允许残留旧条目。
 */
void free_io_page_table_ops(struct io_page_table_ops *ops);

/*
 * Internal structures for page table allocator implementations.
 */

/**
 * @brief 描述一套页表的内部结构
 *
 * 成员说明：
 * - fmt：页表格式；
 * - cookie：IOMMU 驱动提供的不透明标记，会传给各回调；
 * - tlb_sync_pending：私有标志，用于省去多余的 TLB 同步；
 * - cfg：页表配置的副本；
 * - ops：这组页表实际使用的操作集。
 */
struct io_page_table {
    enum io_page_table_fmt   fmt;
    void                    *cookie;
    bool                     tlb_sync_pending;
    struct io_page_table_cfg cfg;
    struct io_page_table_ops ops;
};

#define io_page_table_ops_to_page_table(x) container_of((x), struct io_page_table, ops)

/**
 * @brief 请求底层 IOMMU 同步失效整个 TLB 上下文
 *
 * @details 直接调用 cfg.tlb 中注册的 tlb_flush_all 回调，并把 tlb_sync_pending
 *          置为 TRUE，表示之后仍需一次 tlb_sync 才能保证页表更新对硬件可见。
 *
 * @param[in] iop 页表实例，其 cfg.tlb 必须已由 IOMMU 驱动填好
 *
 * @note 该函数可能在原子上下文被调用，底层回调不得睡眠。
 */

static inline void io_page_table_tlb_flush_all(struct io_page_table *iop)
{
    iop->cfg.tlb->tlb_flush_all(iop->cookie);
    iop->tlb_sync_pending = TRUE;
}

/**
 * @brief 登记一段 IOVA 范围的 TLB 失效请求（可延迟批量执行）
 *
 * @details 调用 cfg.tlb 中注册的 tlb_add_flush 回调登记范围，并置
 *          tlb_sync_pending 为 TRUE，后续由 io_page_table_tlb_sync 统一提交。
 *
 * @param[in] iop 页表实例
 * @param[in] iova 失效范围的起始 IOVA
 * @param[in] size 失效范围长度（字节）
 * @param[in] granule 失效粒度（字节）
 * @param[in] leaf 为 TRUE 时仅失效末级页表项对应的条目
 *
 * @note 该函数可能在原子上下文被调用，底层回调不得睡眠。
 */

static inline void io_page_table_tlb_add_flush(struct io_page_table *iop, physical_addr_t iova, size_t size, size_t granule, bool leaf)
{
    iop->cfg.tlb->tlb_add_flush(iova, size, granule, leaf, iop->cookie);
    iop->tlb_sync_pending = TRUE;
}

/**
 * @brief 提交此前登记的 TLB 失效并等待其生效
 *
 * @details 仅当 tlb_sync_pending 为 TRUE 时调用 cfg.tlb 的 tlb_sync 回调，
 *          随后清除该标志；没有待提交请求时直接返回，避免冗余的同步操作。
 *
 * @param[in] iop 页表实例
 */

static inline void io_page_table_tlb_sync(struct io_page_table *iop)
{
    if (iop->tlb_sync_pending) {
        iop->cfg.tlb->tlb_sync(iop->cookie);
        iop->tlb_sync_pending = FALSE;
    }
}

/**
 * @brief 某种页表格式的分配与释放回调集合
 *
 * 成员说明：
 * - alloc：按 cfg 分配一套页表；
 * - free：释放 iop 关联的页表。
 */
struct io_page_table_init_fns {
    struct io_page_table *(*alloc)(struct io_page_table_cfg *cfg, void *cookie);
    void (*free)(struct io_page_table *iop);
};

extern struct io_page_table_init_fns io_page_table_arm_32_lpae_s1_init_fns;
extern struct io_page_table_init_fns io_page_table_arm_32_lpae_s2_init_fns;
extern struct io_page_table_init_fns io_page_table_arm_64_lpae_s1_init_fns;
extern struct io_page_table_init_fns io_page_table_arm_64_lpae_s2_init_fns;
extern struct io_page_table_init_fns io_page_table_arm_v7s_init_fns;

#endif /* __IO_PGTABLE_H */
