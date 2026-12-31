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
 * @file io-page_table-arm.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief CPU-agnostic ARM page table allocator.
 *
 * The source has been largely adapted from Linux
 * drivers/iommu/io-page_table-arm.c
 *
 * CPU-agnostic ARM page table allocator.
 *
 * Copyright (C) 2014 ARM Limited
 *
 * Author: Will Deacon <will.deacon@arm.com>
 *
 * The original code is licensed under the GPL.
 */

#include <arch_barrier.h>
#include <libs/bitops.h>
#include <libs/log2.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_iommu.h>
#include <vmm_limits.h>
#include <vmm_macros.h>
#include <vmm_stdio.h>

#include "io-page_table.h"

struct arm_lpae_io_page_table {
    struct io_page_table iop;

    int      levels;
    size_t   pgd_size;
    uint64_t pg_shift;
    uint64_t bits_per_level;

    void *pgd;
};

typedef uint64_t arm_lpae_iopte_t;

static bool selftest_running = FALSE;

#define ARM_LPAE_MAX_ADDR_BITS       48
#define ARM_LPAE_S2_MAX_CONCAT_PAGES 16
#define ARM_LPAE_MAX_LEVELS          4

/* Struct accessors */
#define io_page_table_to_data(x)     container_of((x), struct arm_lpae_io_page_table, iop)

#define io_page_table_ops_to_data(x) io_page_table_to_data(io_page_table_ops_to_page_table(x))

/*
 * For consistency with the architecture, we always consider
 * ARM_LPAE_MAX_LEVELS levels, with the walk starting at level n >=0
 */
#define ARM_LPAE_START_LVL(d)        (ARM_LPAE_MAX_LEVELS - (d)->levels)

/*
 * Calculate the right shift amount to get to the portion describing level l
 * in a virtual address mapped by the pagetable in d.
 */
#define ARM_LPAE_LVL_SHIFT(l, d)     ((((d)->levels - ((l) - ARM_LPAE_START_LVL(d) + 1)) * (d)->bits_per_level) + (d)->pg_shift)

#define ARM_LPAE_GRANULE(d)          (1UL << (d)->pg_shift)

#define ARM_LPAE_PAGES_PER_PGD(d)    DIV_ROUND_UP((d)->pgd_size, ARM_LPAE_GRANULE(d))

/*
 * Calculate the index at level l used to map virtual address a using the
 * pagetable in d.
 */
#define ARM_LPAE_PGD_IDX(l, d)       ((l) == ARM_LPAE_START_LVL(d) ? ilog2(ARM_LPAE_PAGES_PER_PGD(d)) : 0)

#define ARM_LPAE_LVL_IDX(a, l, d)    (((uint64_t)(a) >> ARM_LPAE_LVL_SHIFT(l, d)) & ((1 << ((d)->bits_per_level + ARM_LPAE_PGD_IDX(l, d))) - 1))

/* Calculate the block/page mapping size at level l for pagetable in d. */
#define ARM_LPAE_BLOCK_SIZE(l, d)    (1 << (ilog2(sizeof(arm_lpae_iopte_t)) + ((ARM_LPAE_MAX_LEVELS - (l)) * (d)->bits_per_level)))

/* Page table bits */
#define ARM_LPAE_PTE_TYPE_SHIFT      0
#define ARM_LPAE_PTE_TYPE_MASK       0x3

#define ARM_LPAE_PTE_TYPE_BLOCK      1
#define ARM_LPAE_PTE_TYPE_TABLE      3
#define ARM_LPAE_PTE_TYPE_PAGE       3

#define ARM_LPAE_PTE_NSTABLE         (((arm_lpae_iopte_t)1) << 63)
#define ARM_LPAE_PTE_XN              (((arm_lpae_iopte_t)3) << 53)
#define ARM_LPAE_PTE_AF              (((arm_lpae_iopte_t)1) << 10)
#define ARM_LPAE_PTE_SH_NS           (((arm_lpae_iopte_t)0) << 8)
#define ARM_LPAE_PTE_SH_OS           (((arm_lpae_iopte_t)2) << 8)
#define ARM_LPAE_PTE_SH_IS           (((arm_lpae_iopte_t)3) << 8)
#define ARM_LPAE_PTE_NS              (((arm_lpae_iopte_t)1) << 5)
#define ARM_LPAE_PTE_VALID           (((arm_lpae_iopte_t)1) << 0)

#define ARM_LPAE_PTE_ATTR_LO_MASK    (((arm_lpae_iopte_t)0x3ff) << 2)
/* Ignore the contiguous bit for block splitting */
#define ARM_LPAE_PTE_ATTR_HI_MASK    (((arm_lpae_iopte_t)6) << 52)
#define ARM_LPAE_PTE_ATTR_MASK       (ARM_LPAE_PTE_ATTR_LO_MASK | ARM_LPAE_PTE_ATTR_HI_MASK)

/* Stage-1 PTE */
#define ARM_LPAE_PTE_AP_UNPRIV       (((arm_lpae_iopte_t)1) << 6)
#define ARM_LPAE_PTE_AP_RDONLY       (((arm_lpae_iopte_t)2) << 6)
#define ARM_LPAE_PTE_ATTRINDX_SHIFT  2
#define ARM_LPAE_PTE_nG              (((arm_lpae_iopte_t)1) << 11)

/* Stage-2 PTE */
#define ARM_LPAE_PTE_HAP_FAULT       (((arm_lpae_iopte_t)0) << 6)
#define ARM_LPAE_PTE_HAP_READ        (((arm_lpae_iopte_t)1) << 6)
#define ARM_LPAE_PTE_HAP_WRITE       (((arm_lpae_iopte_t)2) << 6)
#define ARM_LPAE_PTE_MEMATTR_OIWB    (((arm_lpae_iopte_t)0xf) << 2)
#define ARM_LPAE_PTE_MEMATTR_NC      (((arm_lpae_iopte_t)0x5) << 2)
#define ARM_LPAE_PTE_MEMATTR_DEV     (((arm_lpae_iopte_t)0x1) << 2)

/* Register bits */
#define ARM_32_LPAE_TCR_EAE          (1 << 31)
#define ARM_64_LPAE_S2_TCR_RES1      (1 << 31)

#define ARM_LPAE_TCR_EPD1            (1 << 23)

#define ARM_LPAE_TCR_TG0_4K          (0 << 14)
#define ARM_LPAE_TCR_TG0_64K         (1 << 14)
#define ARM_LPAE_TCR_TG0_16K         (2 << 14)

#define ARM_LPAE_TCR_SH0_SHIFT       12
#define ARM_LPAE_TCR_SH0_MASK        0x3
#define ARM_LPAE_TCR_SH_NS           0
#define ARM_LPAE_TCR_SH_OS           2
#define ARM_LPAE_TCR_SH_IS           3

#define ARM_LPAE_TCR_ORGN0_SHIFT     10
#define ARM_LPAE_TCR_IRGN0_SHIFT     8
#define ARM_LPAE_TCR_RGN_MASK        0x3
#define ARM_LPAE_TCR_RGN_NC          0
#define ARM_LPAE_TCR_RGN_WBWA        1
#define ARM_LPAE_TCR_RGN_WT          2
#define ARM_LPAE_TCR_RGN_WB          3

#define ARM_LPAE_TCR_SL0_SHIFT       6
#define ARM_LPAE_TCR_SL0_MASK        0x3

#define ARM_LPAE_TCR_T0SZ_SHIFT      0
#define ARM_LPAE_TCR_SZ_MASK         0xf

#define ARM_LPAE_TCR_PS_SHIFT        16
#define ARM_LPAE_TCR_PS_MASK         0x7

#define ARM_LPAE_TCR_IPS_SHIFT       32
#define ARM_LPAE_TCR_IPS_MASK        0x7

#define ARM_LPAE_TCR_PS_32_BIT       0x0ULL
#define ARM_LPAE_TCR_PS_36_BIT       0x1ULL
#define ARM_LPAE_TCR_PS_40_BIT       0x2ULL
#define ARM_LPAE_TCR_PS_42_BIT       0x3ULL
#define ARM_LPAE_TCR_PS_44_BIT       0x4ULL
#define ARM_LPAE_TCR_PS_48_BIT       0x5ULL

#define ARM_LPAE_MAIR_ATTR_SHIFT(n)  ((n) << 3)
#define ARM_LPAE_MAIR_ATTR_MASK      0xff
#define ARM_LPAE_MAIR_ATTR_DEVICE    0x04
#define ARM_LPAE_MAIR_ATTR_NC        0x44
#define ARM_LPAE_MAIR_ATTR_WBRWA     0xff
#define ARM_LPAE_MAIR_ATTR_IDX_NC    0
#define ARM_LPAE_MAIR_ATTR_IDX_CACHE 1
#define ARM_LPAE_MAIR_ATTR_IDX_DEV   2

/**
 * @brief 把表项中的输出地址转换为可访问的虚拟地址
 *
 * @details 取表项低 48 位并按页粒度向下对齐得到物理地址，再通过宿主地址空间
 *          换算成虚拟地址。
 *
 * @param[in] pte 表项（表描述符或块/页描述符）
 * @param[in] d 页表私有结构，提供页粒度
 *
 * @return 对应的虚拟地址指针
 *
 * @note 物理地址换算失败时直接 BUG_ON，调用者无法得到错误返回。
 */
static arm_lpae_iopte_t *iopte_deref(arm_lpae_iopte_t pte, struct arm_lpae_io_page_table *d)
{
    int             rc;
    virtual_addr_t  va = 0x0;
    physical_addr_t pa = ((pte) & ((1ULL << ARM_LPAE_MAX_ADDR_BITS) - 1) & ~(ARM_LPAE_GRANULE(d) - 1ULL));

    rc                 = vmm_host_physicalAddr_to_virtualAddr(pa, &va);
    BUG_ON(rc);

    return (arm_lpae_iopte_t *)va;
}

#define iopte_type(pte, l) (((pte) >> ARM_LPAE_PTE_TYPE_SHIFT) & ARM_LPAE_PTE_TYPE_MASK)

#define iopte_prot(pte)    ((pte) & ARM_LPAE_PTE_ATTR_MASK)

#define iopte_leaf(pte, l)                                                                                                                           \
    (l == (ARM_LPAE_MAX_LEVELS - 1) ? (iopte_type(pte, l) == ARM_LPAE_PTE_TYPE_PAGE) : (iopte_type(pte, l) == ARM_LPAE_PTE_TYPE_BLOCK))

#define iopte_to_pfn(pte, d) (((pte) & ((1ULL << ARM_LPAE_MAX_ADDR_BITS) - 1)) >> (d)->pg_shift)

#define pfn_to_iopte(pfn, d) (((pfn) << (d)->pg_shift) & ((1ULL << ARM_LPAE_MAX_ADDR_BITS) - 1))

/**
 * @brief 分配并清零一页或多页页表内存
 *
 * @details 按 size 换算页数调用 vmm_host_alloc_pages 分配不可缓存的普通内存，
 *          再以 8 字节为单位把整块内存清零。
 *
 * @param[in] size 需要的字节数，按页向上取整
 * @param[in] cfg 页表配置，未使用
 *
 * @return 成功返回内存虚拟地址；分配失败返回 NULL
 *
 * @note 属代码现状，本批仅登记不改：清零循环在检查分配结果之前执行，
 *       分配失败时会写地址 0 起始的区域。
 */

static void *__arm_lpae_alloc_pages(size_t size, struct io_page_table_cfg *cfg)
{
    size_t p;

    virtual_addr_t pages = vmm_host_alloc_pages(VMM_SIZE_TO_PAGE(size), VMM_MEMORY_FLAGS_NORMAL_NOCACHE);

    for (p = 0; p < (VMM_SIZE_TO_PAGE(size) * VMM_PAGE_SIZE); p += 8) {
        *(uint64_t *)(pages + p) = 0x0;
    }

    return (!pages) ? NULL : (void *)pages;
}

/**
 * @brief 释放页表占用的宿主页
 *
 * @param[in] pages 页表虚拟地址
 * @param[in] size 字节数，按页向上取整后释放
 * @param[in] cfg 页表配置，未使用
 */

static void __arm_lpae_free_pages(void *pages, size_t size, struct io_page_table_cfg *cfg)
{
    vmm_host_free_pages((virtual_addr_t)pages, VMM_SIZE_TO_PAGE(size));
}

/**
 * @brief 写入一个页表项并执行内存屏障
 *
 * @param[in] ptep 目标表项指针
 * @param[in] pte 要写入的表项值
 * @param[in] cfg 页表配置，未使用
 */

static void __arm_lpae_set_pte(arm_lpae_iopte_t *ptep, arm_lpae_iopte_t pte, struct io_page_table_cfg *cfg)
{
    *ptep = pte;
    arch_smp_mb();
}

static int __arm_lpae_unmap(struct arm_lpae_io_page_table *data, physical_addr_t iova, size_t size, int lvl, arm_lpae_iopte_t *ptep);

/**
 * @brief 在指定层级安装一个叶表项
 *
 * @details 若目标位置已是叶表项，说明重复映射，返回 VMM_ERR_EXIST；若是表描述符，
 *          先以该块起始地址递归 unmap 并释放旧表，以便改写为块表项。随后按
 *          quirk 置 NS 位，末级装页描述符、其余级装块描述符，统一加 AF 与
 *          内部共享属性，最后填入输出地址并写入。
 *
 * @param[in] data 页表私有结构
 * @param[in] iova 映射起始 IOVA
 * @param[in] paddr 映射起始物理地址
 * @param[in] prot 由 arm_lpae_prot_to_pte 生成的属性位
 * @param[in] lvl 安装表项的层级
 * @param[in] ptep 目标表项位置
 *
 * @return 0 表示成功；VMM_ERR_EXIST 表示已被映射；VMM_ERR_INVALID 表示旧表
 *         释放失败
 */

static int arm_lpae_init_pte(
    struct arm_lpae_io_page_table *data, physical_addr_t iova, physical_addr_t paddr, arm_lpae_iopte_t prot, int lvl, arm_lpae_iopte_t *ptep)
{
    arm_lpae_iopte_t          pte = prot;
    struct io_page_table_cfg *cfg = &data->iop.cfg;

    if (iopte_leaf(*ptep, lvl)) {
        /* We require an unmap first */
        WARN_ON(!selftest_running);
        return VMM_ERR_EXIST;
    } else if (iopte_type(*ptep, lvl) == ARM_LPAE_PTE_TYPE_TABLE) {
        /*
         * We need to unmap and free the old table before
         * overwriting it with a block entry.
         */
        arm_lpae_iopte_t *tblp;
        size_t            size = ARM_LPAE_BLOCK_SIZE(lvl, data);

        tblp                   = ptep - ARM_LPAE_LVL_IDX(iova, lvl, data);

        if (WARN_ON(__arm_lpae_unmap(data, iova, size, lvl, tblp) != size)) {
            return VMM_ERR_INVALID;
        }
    }

    if (cfg->quirks & IO_PGTABLE_QUIRK_ARM_NS) {
        pte |= ARM_LPAE_PTE_NS;
    }

    if (lvl == ARM_LPAE_MAX_LEVELS - 1) {
        pte |= ARM_LPAE_PTE_TYPE_PAGE;
    } else {
        pte |= ARM_LPAE_PTE_TYPE_BLOCK;
    }

    pte |= ARM_LPAE_PTE_AF | ARM_LPAE_PTE_SH_IS;
    pte |= pfn_to_iopte(paddr >> data->pg_shift, data);

    __arm_lpae_set_pte(ptep, pte, cfg);
    return 0;
}

/**
 * @brief 递归建立 LPAE 页表映射
 *
 * @details 先定位本层表项：若本次长度正好等于本层块大小且该大小被支持，就直接
 *          安装叶表项；否则在末级报错，否则取下一级表——表项为空时分配新表并把
 *          其物理地址连同表描述符类型（以及可选的 NSTABLE 位）写入父表项，已有
 *          表项时解析出子表指针，然后递归到下一层。
 *
 * @param[in] data 页表私有结构
 * @param[in] iova 映射起始 IOVA
 * @param[in] paddr 映射起始物理地址
 * @param[in] size 映射长度
 * @param[in] prot 属性位
 * @param[in] lvl 当前层级
 * @param[in] ptep 当前层表项基址
 *
 * @return 0 表示成功；VMM_ERR_NOMEM 表示分配子表失败；VMM_ERR_INVALID 表示
 *         层级越界或叶表项初始化失败；其余为地址换算错误码
 */

static int __arm_lpae_map(
    struct arm_lpae_io_page_table *data, physical_addr_t iova, physical_addr_t paddr, size_t size, arm_lpae_iopte_t prot, int lvl,
    arm_lpae_iopte_t *ptep)
{
    int                       rc;
    physical_addr_t           pa;
    arm_lpae_iopte_t         *cptep, pte;
    size_t                    block_size = ARM_LPAE_BLOCK_SIZE(lvl, data);
    struct io_page_table_cfg *cfg        = &data->iop.cfg;

    /* Find our entry at the current level */
    ptep += ARM_LPAE_LVL_IDX(iova, lvl, data);

    /* If we can install a leaf entry at this level, then do so */
    if (size == block_size && (size & cfg->pgsize_bitmap)) {
        return arm_lpae_init_pte(data, iova, paddr, prot, lvl, ptep);
    }

    /* We can't allocate tables at the final level */
    if (WARN_ON(lvl >= ARM_LPAE_MAX_LEVELS - 1)) {
        return VMM_ERR_INVALID;
    }

    /* Grab a pointer to the next level */
    pte = *ptep;

    if (!pte) {
        cptep = __arm_lpae_alloc_pages(ARM_LPAE_GRANULE(data), cfg);

        if (!cptep) {
            return VMM_ERR_NOMEM;
        }

        rc = vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)cptep, &pa);

        if (rc) {
            return rc;
        }

        pte = pa | ARM_LPAE_PTE_TYPE_TABLE;

        if (cfg->quirks & IO_PGTABLE_QUIRK_ARM_NS) {
            pte |= ARM_LPAE_PTE_NSTABLE;
        }

        __arm_lpae_set_pte(ptep, pte, cfg);
    } else {
        cptep = iopte_deref(pte, data);
    }

    /* Rinse, repeat */
    return __arm_lpae_map(data, iova, paddr, size, prot, lvl + 1, cptep);
}

/**
 * @brief 把通用 IOMMU 保护标志转换为 LPAE 表项属性
 *
 * @details 一级转换（S1）：以非特权访问加 nG 为基值，只读映射加 AP_RDONLY，
 *          MMIO 与可缓存分别选择 MAIR 中的 Device、Cache 索引。二级转换（S2）：
 *          由 HAP 位表示读写权限，并用 MEMATTR 位选择 Device/OIWB/NC 内存属性。
 *          两种格式都按需追加 XN 位。
 *
 * @param[in] data 页表私有结构，其 iop.fmt 决定使用一级还是二级格式
 * @param[in] prot VMM_IOMMU_* 保护标志
 *
 * @return 不含输出地址的表项属性位
 */

static arm_lpae_iopte_t arm_lpae_prot_to_pte(struct arm_lpae_io_page_table *data, int prot)
{
    arm_lpae_iopte_t pte;

    if (data->iop.fmt == ARM_64_LPAE_S1 || data->iop.fmt == ARM_32_LPAE_S1) {
        pte = ARM_LPAE_PTE_AP_UNPRIV | ARM_LPAE_PTE_nG;

        if (!(prot & VMM_IOMMU_WRITE) && (prot & VMM_IOMMU_READ)) {
            pte |= ARM_LPAE_PTE_AP_RDONLY;
        }

        if (prot & VMM_IOMMU_MMIO) {
            pte |= (ARM_LPAE_MAIR_ATTR_IDX_DEV << ARM_LPAE_PTE_ATTRINDX_SHIFT);
        } else if (prot & VMM_IOMMU_CACHE) {
            pte |= (ARM_LPAE_MAIR_ATTR_IDX_CACHE << ARM_LPAE_PTE_ATTRINDX_SHIFT);
        }
    } else {
        pte = ARM_LPAE_PTE_HAP_FAULT;

        if (prot & VMM_IOMMU_READ) {
            pte |= ARM_LPAE_PTE_HAP_READ;
        }

        if (prot & VMM_IOMMU_WRITE) {
            pte |= ARM_LPAE_PTE_HAP_WRITE;
        }

        if (prot & VMM_IOMMU_MMIO) {
            pte |= ARM_LPAE_PTE_MEMATTR_DEV;
        } else if (prot & VMM_IOMMU_CACHE) {
            pte |= ARM_LPAE_PTE_MEMATTR_OIWB;
        } else {
            pte |= ARM_LPAE_PTE_MEMATTR_NC;
        }
    }

    if (prot & VMM_IOMMU_NOEXEC) {
        pte |= ARM_LPAE_PTE_XN;
    }

    return pte;
}

/**
 * @brief 页表操作集的 map 回调
 *
 * @details 无读写权限时直接返回 0；否则把保护标志转成表项属性，从起始层级
 *          递归建立映射，最后执行 SMP 写屏障保证表项对遍历器可见。
 *
 * @param[in] ops 页表操作集
 * @param[in] iova 映射起始 IOVA
 * @param[in] paddr 映射起始物理地址
 * @param[in] size 映射长度，需按页对齐
 * @param[in] iommu_prot VMM_IOMMU_* 保护标志
 *
 * @return 0 表示成功或无需映射；否则为建表过程的错误码
 */

static int arm_lpae_map(struct io_page_table_ops *ops, physical_addr_t iova, physical_addr_t paddr, size_t size, int iommu_prot)
{
    struct arm_lpae_io_page_table *data = io_page_table_ops_to_data(ops);
    arm_lpae_iopte_t              *ptep = data->pgd;
    int                            ret, lvl = ARM_LPAE_START_LVL(data);
    arm_lpae_iopte_t               prot;

    /* If no access, then nothing to do */
    if (!(iommu_prot & (VMM_IOMMU_READ | VMM_IOMMU_WRITE))) {
        return 0;
    }

    prot = arm_lpae_prot_to_pte(data, iommu_prot);
    ret  = __arm_lpae_map(data, iova, paddr, size, prot, lvl, ptep);
    /*
     * Synchronise all PTE updates for the new mapping before there's
     * a chance for anything to kick off a table walk for the new iova.
     */
    arch_smp_wmb();

    return ret;
}

/**
 * @brief 递归释放一棵页表子树
 *
 * @details 起始层使用 pgd_size（可能由多个页拼接），其余层使用一个页粒度作为
 *          表大小；末级没有子表，只处理表项本身。随后遍历表项，对表描述符解析
 *          出子表并递归释放，最后释放本层占用的页。
 *
 * @param[in] data 页表私有结构
 * @param[in] lvl 当前层级
 * @param[in] ptep 当前页表起始地址
 */

static void __arm_lpae_free_page_table(struct arm_lpae_io_page_table *data, int lvl, arm_lpae_iopte_t *ptep)
{
    arm_lpae_iopte_t *start, *end;
    uint64_t          table_size;

    if (lvl == ARM_LPAE_START_LVL(data)) {
        table_size = data->pgd_size;
    } else {
        table_size = ARM_LPAE_GRANULE(data);
    }

    start = ptep;

    /* Only leaf entries at the last level */
    if (lvl == ARM_LPAE_MAX_LEVELS - 1) {
        end = ptep;
    } else {
        end = (void *)ptep + table_size;
    }

    while (ptep != end) {
        arm_lpae_iopte_t pte = *ptep++;

        if (!pte || iopte_leaf(pte, lvl)) {
            continue;
        }

        __arm_lpae_free_page_table(data, lvl + 1, iopte_deref(pte, data));
    }

    __arm_lpae_free_pages(start, table_size, &data->iop.cfg);
}

/**
 * @brief 释放整套 LPAE 页表
 *
 * @details 从起始层级递归释放整棵页表树，然后释放页表私有结构。
 *
 * @param[in] iop 由某个 arm_*_lpae_alloc_page_table_* 返回的页表实例
 */

static void arm_lpae_free_page_table(struct io_page_table *iop)
{
    struct arm_lpae_io_page_table *data = io_page_table_to_data(iop);

    __arm_lpae_free_page_table(data, ARM_LPAE_START_LVL(data), data->pgd);
    vmm_free(data);
}

/**
 * @brief 拆分块表项并只解除其中一段的映射
 *
 * @details 以块大小对齐出块范围，用 iopte_to_pfn 取得块起始物理地址，按 size
 *          逐段遍历：跳过要解除的段，其余段借助栈上临时表项构造表项指针，递归
 *          调用 __arm_lpae_map 重新映射为更小粒度的表项。全部成功后把临时表项
 *          写回父表项，并对整个块登记 TLB 失效。
 *
 * @param[in] data 页表私有结构
 * @param[in] iova 要解除映射的 IOVA
 * @param[in] size 要解除映射的长度
 * @param[in] prot 原块表项的属性位
 * @param[in] lvl 块表项所在层级
 * @param[in] ptep 块表项位置
 * @param[in] block_size 该层块大小
 *
 * @return 成功返回已解除的字节数 size；重新映射失败返回 0 表示未解除
 */

static int arm_lpae_split_block_unmap(
    struct arm_lpae_io_page_table *data, physical_addr_t iova, size_t size, arm_lpae_iopte_t prot, int lvl, arm_lpae_iopte_t *ptep, size_t block_size)
{
    physical_addr_t  block_start, block_end;
    physical_addr_t  block_paddr;
    arm_lpae_iopte_t table = 0;

    block_start            = iova & ~(block_size - 1);
    block_end              = block_start + block_size;
    block_paddr            = iopte_to_pfn(*ptep, data) << data->pg_shift;

    for (; block_start < block_end; block_start += size, block_paddr += size) {
        arm_lpae_iopte_t *tablep;

        /* Unmap! */
        if (block_start == iova) {
            continue;
        }

        /* __arm_lpae_map expects a pointer to the start of the table */
        tablep = &table - ARM_LPAE_LVL_IDX(block_start, lvl, data);

        if (__arm_lpae_map(data, block_start, block_paddr, size, prot, lvl, tablep) < 0) {
            if (table) {
                /* Free the table we allocated */
                tablep = iopte_deref(table, data);
                __arm_lpae_free_page_table(data, lvl + 1, tablep);
            }

            return 0; /* Bytes unmapped */
        }
    }

    __arm_lpae_set_pte(ptep, table, &data->iop.cfg);
    iova &= ~(block_size - 1);
    io_page_table_tlb_add_flush(&data->iop, iova, block_size, block_size, true);
    return size;
}

/**
 * @brief 递归解除 LPAE 映射
 *
 * @details 层级越界或表项为空时告警并返回 0。若本次长度恰好等于本层块大小，
 *          清零该表项：非叶表项还要登记部分表遍历失效、同步并递归释放下级表，
 *          叶表项则登记整块 TLB 失效，最终返回 size。若本层是叶表项但长度更小，
 *          调用 arm_lpae_split_block_unmap 拆分后部分解除；否则继续向下一层递归。
 *
 * @param[in] data 页表私有结构
 * @param[in] iova 起始 IOVA
 * @param[in] size 解除长度
 * @param[in] lvl 当前层级
 * @param[in] ptep 当前层表项基址
 *
 * @return 已解除的字节数；异常情况返回 0
 */

static int __arm_lpae_unmap(struct arm_lpae_io_page_table *data, physical_addr_t iova, size_t size, int lvl, arm_lpae_iopte_t *ptep)
{
    arm_lpae_iopte_t      pte;
    struct io_page_table *iop        = &data->iop;
    size_t                block_size = ARM_LPAE_BLOCK_SIZE(lvl, data);

    /* Something went horribly wrong and we ran out of page table */
    if (WARN_ON(lvl == ARM_LPAE_MAX_LEVELS)) {
        return 0;
    }

    ptep += ARM_LPAE_LVL_IDX(iova, lvl, data);
    pte = *ptep;

    if (WARN_ON(!pte)) {
        return 0;
    }

    /* If the size matches this level, we're in the right place */
    if (size == block_size) {
        __arm_lpae_set_pte(ptep, 0, &iop->cfg);

        if (!iopte_leaf(pte, lvl)) {
            /* Also flush any partial walks */
            io_page_table_tlb_add_flush(iop, iova, size, ARM_LPAE_GRANULE(data), false);
            io_page_table_tlb_sync(iop);
            ptep = iopte_deref(pte, data);
            __arm_lpae_free_page_table(data, lvl + 1, ptep);
        } else {
            io_page_table_tlb_add_flush(iop, iova, size, size, true);
        }

        return size;
    } else if (iopte_leaf(pte, lvl)) {
        /*
         * Insert a table at the next level to map the old region,
         * minus the part we want to unmap
         */
        return arm_lpae_split_block_unmap(data, iova, size, iopte_prot(pte), lvl, ptep, block_size);
    }

    /* Keep on walkin' */
    ptep = iopte_deref(pte, data);
    return __arm_lpae_unmap(data, iova, size, lvl + 1, ptep);
}

/**
 * @brief 页表操作集的 unmap 回调
 *
 * @details 从起始层级递归解除映射，只要有实际解除的表项就提交一次 TLB 同步。
 *
 * @param[in] ops 页表操作集
 * @param[in] iova 起始 IOVA
 * @param[in] size 解除长度
 *
 * @return 实际解除的字节数，0 表示没有解除任何映射
 */

static int arm_lpae_unmap(struct io_page_table_ops *ops, physical_addr_t iova, size_t size)
{
    size_t                         unmapped;
    struct arm_lpae_io_page_table *data = io_page_table_ops_to_data(ops);
    arm_lpae_iopte_t              *ptep = data->pgd;
    int                            lvl  = ARM_LPAE_START_LVL(data);

    unmapped                            = __arm_lpae_unmap(data, iova, size, lvl, ptep);

    if (unmapped) {
        io_page_table_tlb_sync(&data->iop);
    }

    return unmapped;
}

/**
 * @brief 页表操作集的 IOVA 到物理地址转换回调
 *
 * @details 从起始层级逐级查表：指针或表项为空即失败，遇到叶表项则用该层块大小
 *          取 IOVA 低位、用 iopte_to_pfn 取输出页帧，拼成物理地址返回。
 *
 * @param[in] ops 页表操作集
 * @param[in] iova 待转换的 IOVA
 *
 * @return 对应的物理地址；未建立映射时返回 0
 */

static physical_addr_t arm_lpae_iova_to_phys(struct io_page_table_ops *ops, physical_addr_t iova)
{
    struct arm_lpae_io_page_table *data = io_page_table_ops_to_data(ops);
    arm_lpae_iopte_t               pte, *ptep = data->pgd;
    int                            lvl = ARM_LPAE_START_LVL(data);

    do {
        /* Valid IOPTE pointer? */
        if (!ptep) {
            return 0;
        }

        /* Grab the IOPTE we're interested in */
        pte = *(ptep + ARM_LPAE_LVL_IDX(iova, lvl, data));

        /* Valid entry? */
        if (!pte) {
            return 0;
        }

        /* Leaf entry? */
        if (iopte_leaf(pte, lvl)) {
            goto found_translation;
        }

        /* Take it to the next level */
        ptep = iopte_deref(pte, data);
    } while (++lvl < ARM_LPAE_MAX_LEVELS);

    /* Ran out of page tables to walk */
    return 0;

found_translation:
    iova &= (ARM_LPAE_BLOCK_SIZE(lvl, data) - 1);
    return ((physical_addr_t)iopte_to_pfn(pte, data) << data->pg_shift) | iova;
}

/**
 * @brief 依据配置的页大小位图收敛出唯一的粒度与配套块大小
 *
 * @details 优先选择宿主页大小；否则取位图中大于宿主页大小的最高位，若没有则取
 *          小于宿主页大小的最低位。据此把 pgsize_bitmap 限制为该粒度对应的
 *          粒度加块大小组合：4KiB 配 2MiB/1GiB、16KiB 配 32MiB、64KiB 配
 *          512MiB；无法确定粒度时清空位图。
 *
 * @param[in,out] cfg 页表配置，pgsize_bitmap 被就地收敛
 */

static void arm_lpae_restrict_pgsizes(struct io_page_table_cfg *cfg)
{
    uint64_t granule;

    /*
     * We need to restrict the supported page sizes to match the
     * translation regime for a particular granule. Aim to match
     * the CPU page size if possible, otherwise prefer smaller sizes.
     * While we're at it, restrict the block sizes to match the
     * chosen granule.
     */
    if (cfg->pgsize_bitmap & VMM_PAGE_SIZE) {
        granule = VMM_PAGE_SIZE;
    } else if (cfg->pgsize_bitmap & ~VMM_PAGE_MASK) {
        granule = 1UL << __fls(cfg->pgsize_bitmap & ~VMM_PAGE_MASK);
    } else if (cfg->pgsize_bitmap & VMM_PAGE_MASK) {
        granule = 1UL << __ffs(cfg->pgsize_bitmap & VMM_PAGE_MASK);
    } else {
        granule = 0;
    }

    switch (granule) {
        case SZ_4K:
            cfg->pgsize_bitmap &= (SZ_4K | SZ_2M | SZ_1G);
            break;

        case SZ_16K:
            cfg->pgsize_bitmap &= (SZ_16K | SZ_32M);
            break;

        case SZ_64K:
            cfg->pgsize_bitmap &= (SZ_64K | SZ_512M);
            break;

        default:
            cfg->pgsize_bitmap = 0;
    }
}

/**
 * @brief 分配 LPAE 页表私有结构并计算表结构参数
 *
 * @details 先收敛页大小位图，要求至少支持 4KiB/16KiB/64KiB 之一且输入、输出
 *          地址位宽都不超过 48 位；随后按位图中最低位确定页粒度 pg_shift，用表项
 *          大小推出每层位数 bits_per_level，再根据 ias 计算遍历层数与首层
 *          （pgd）大小，并安装 map/unmap/iova_to_phys 回调。此时尚未分配页表内存。
 *
 * @param[in,out] cfg 页表配置，pgsize_bitmap 会被收敛
 *
 * @return 成功返回私有结构；页大小或地址位宽不受支持、内存不足时返回 NULL
 */

static struct arm_lpae_io_page_table *arm_lpae_alloc_page_table(struct io_page_table_cfg *cfg)
{
    uint64_t                       va_bits, pgd_bits;
    struct arm_lpae_io_page_table *data;

    arm_lpae_restrict_pgsizes(cfg);

    if (!(cfg->pgsize_bitmap & (SZ_4K | SZ_16K | SZ_64K))) {
        return NULL;
    }

    if (cfg->ias > ARM_LPAE_MAX_ADDR_BITS) {
        return NULL;
    }

    if (cfg->oas > ARM_LPAE_MAX_ADDR_BITS) {
        return NULL;
    }

    data = vmm_zalloc(sizeof(*data));

    if (!data) {
        return NULL;
    }

    data->pg_shift       = __ffs(cfg->pgsize_bitmap);
    data->bits_per_level = data->pg_shift - ilog2(sizeof(arm_lpae_iopte_t));

    va_bits              = cfg->ias - data->pg_shift;
    data->levels         = DIV_ROUND_UP(va_bits, data->bits_per_level);

    /* Calculate the actual size of our pgd (without concatenation) */
    pgd_bits             = va_bits - (data->bits_per_level * (data->levels - 1));
    data->pgd_size       = 1UL << (pgd_bits + ilog2(sizeof(arm_lpae_iopte_t)));

    data->iop.ops        = (struct io_page_table_ops){
               .map          = arm_lpae_map,
               .unmap        = arm_lpae_unmap,
               .iova_to_phys = arm_lpae_iova_to_phys,
    };

    return data;
}

/**
 * @brief 分配 64 位一级转换（S1）LPAE 页表
 *
 * @details 仅允许 ARM_NS 与 NO_DMA 两种 quirk。调用 arm_lpae_alloc_page_table
 *          得到表结构参数后，按粒度设置 TCR 的 TG0、按 oas 设置 IPS、用 ias
 *          计算 T0SZ，并置 EPD1 关闭 TTBR1 的推测性遍历；同时配置 MAIR0 中
 *          NC、WB-RWA、Device 三个属性索引。最后分配并清零 pgd，把其物理地址
 *          写入 TTBR0，TTBR1 置 0。
 *
 * @param[in,out] cfg 页表配置，返回时 arm_lpae_s1_cfg 被填充
 * @param[in] cookie IOMMU 驱动私有数据，未使用
 *
 * @return 成功返回页表实例；quirk、页大小或 oas 非法、内存或地址换算失败时
 *         返回 NULL
 */

static struct io_page_table *arm_64_lpae_alloc_page_table_s1(struct io_page_table_cfg *cfg, void *cookie)
{
    int                            rc;
    uint64_t                       reg;
    physical_addr_t                pa;
    struct arm_lpae_io_page_table *data;

    if (cfg->quirks & ~(IO_PGTABLE_QUIRK_ARM_NS | IO_PGTABLE_QUIRK_NO_DMA)) {
        return NULL;
    }

    data = arm_lpae_alloc_page_table(cfg);

    if (!data) {
        return NULL;
    }

    /* TCR */
    reg = (ARM_LPAE_TCR_SH_IS << ARM_LPAE_TCR_SH0_SHIFT) | (ARM_LPAE_TCR_RGN_NC << ARM_LPAE_TCR_IRGN0_SHIFT) |
          (ARM_LPAE_TCR_RGN_NC << ARM_LPAE_TCR_ORGN0_SHIFT);

    switch (ARM_LPAE_GRANULE(data)) {
        case SZ_4K:
            reg |= ARM_LPAE_TCR_TG0_4K;
            break;

        case SZ_16K:
            reg |= ARM_LPAE_TCR_TG0_16K;
            break;

        case SZ_64K:
            reg |= ARM_LPAE_TCR_TG0_64K;
            break;
        default:
            break;
    }

    switch (cfg->oas) {
        case 32:
            reg |= (ARM_LPAE_TCR_PS_32_BIT << ARM_LPAE_TCR_IPS_SHIFT);
            break;

        case 36:
            reg |= (ARM_LPAE_TCR_PS_36_BIT << ARM_LPAE_TCR_IPS_SHIFT);
            break;

        case 40:
            reg |= (ARM_LPAE_TCR_PS_40_BIT << ARM_LPAE_TCR_IPS_SHIFT);
            break;

        case 42:
            reg |= (ARM_LPAE_TCR_PS_42_BIT << ARM_LPAE_TCR_IPS_SHIFT);
            break;

        case 44:
            reg |= (ARM_LPAE_TCR_PS_44_BIT << ARM_LPAE_TCR_IPS_SHIFT);
            break;

        case 48:
            reg |= (ARM_LPAE_TCR_PS_48_BIT << ARM_LPAE_TCR_IPS_SHIFT);
            break;

        default:
            goto out_free_data;
    }

    reg |= (64ULL - cfg->ias) << ARM_LPAE_TCR_T0SZ_SHIFT;

    /* Disable speculative walks through TTBR1 */
    reg |= ARM_LPAE_TCR_EPD1;
    cfg->arm_lpae_s1_cfg.tcr = reg;

    /* MAIRs */
    reg                      = (ARM_LPAE_MAIR_ATTR_NC << ARM_LPAE_MAIR_ATTR_SHIFT(ARM_LPAE_MAIR_ATTR_IDX_NC)) |
          (ARM_LPAE_MAIR_ATTR_WBRWA << ARM_LPAE_MAIR_ATTR_SHIFT(ARM_LPAE_MAIR_ATTR_IDX_CACHE)) |
          (ARM_LPAE_MAIR_ATTR_DEVICE << ARM_LPAE_MAIR_ATTR_SHIFT(ARM_LPAE_MAIR_ATTR_IDX_DEV));

    cfg->arm_lpae_s1_cfg.mair[0] = reg;
    cfg->arm_lpae_s1_cfg.mair[1] = 0;

    /* Looking good; allocate a pgd */
    data->pgd                    = __arm_lpae_alloc_pages(data->pgd_size, cfg);

    if (!data->pgd) {
        goto out_free_data;
    }

    /* Ensure the empty pgd is visible before any actual TTBR write */
    arch_smp_wmb();

    rc = vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)data->pgd, &pa);

    if (rc) {
        goto out_free_pgd;
    }

    /* TTBRs */
    cfg->arm_lpae_s1_cfg.ttbr[0] = pa;
    cfg->arm_lpae_s1_cfg.ttbr[1] = 0;
    return &data->iop;

out_free_pgd:
    __arm_lpae_free_pages(data->pgd, data->pgd_size, cfg);
out_free_data:
    vmm_free(data);
    return NULL;
}

/**
 * @brief 分配 64 位二级转换（S2）LPAE 页表
 *
 * @details 仅允许 NO_DMA quirk（NS 位在 S2 无意义）。若遍历层数为 4 且首层
 *          页数不超过 ARM_LPAE_S2_MAX_CONCAT_PAGES，则把首层多页拼接为一张
 *          更大的表并减少一层，以缩短遍历深度。随后构造 VTCR：置 RES1、内部
 *          共享、各级 cache 属性 NC、按粒度设置 TG0（4KiB 时 SL0 编码需加一）、
 *          按 oas 设置 PS、由 ias 计算 T0SZ、填入 SL0。最后分配 pgd 并把物理
 *          地址写入 VTTBR。
 *
 * @param[in,out] cfg 页表配置，返回时 arm_lpae_s2_cfg 被填充
 * @param[in] cookie IOMMU 驱动私有数据，未使用
 *
 * @return 成功返回页表实例；quirk、页大小或 oas 非法、内存或地址换算失败时
 *         返回 NULL
 */

static struct io_page_table *arm_64_lpae_alloc_page_table_s2(struct io_page_table_cfg *cfg, void *cookie)
{
    int                            rc;
    uint64_t                       reg, sl;
    physical_addr_t                pa;
    struct arm_lpae_io_page_table *data;

    /* The NS quirk doesn't apply at stage 2 */
    if (cfg->quirks & ~IO_PGTABLE_QUIRK_NO_DMA) {
        return NULL;
    }

    data = arm_lpae_alloc_page_table(cfg);

    if (!data) {
        return NULL;
    }

    /*
     * Concatenate PGDs at level 1 if possible in order to reduce
     * the depth of the stage-2 walk.
     */
    if (data->levels == ARM_LPAE_MAX_LEVELS) {
        uint64_t pgd_pages;

        pgd_pages = data->pgd_size >> ilog2(sizeof(arm_lpae_iopte_t));

        if (pgd_pages <= ARM_LPAE_S2_MAX_CONCAT_PAGES) {
            data->pgd_size = pgd_pages << data->pg_shift;
            data->levels--;
        }
    }

    /* VTCR */
    reg = ARM_64_LPAE_S2_TCR_RES1 | (ARM_LPAE_TCR_SH_IS << ARM_LPAE_TCR_SH0_SHIFT) | (ARM_LPAE_TCR_RGN_NC << ARM_LPAE_TCR_IRGN0_SHIFT) |
          (ARM_LPAE_TCR_RGN_NC << ARM_LPAE_TCR_ORGN0_SHIFT);

    sl = ARM_LPAE_START_LVL(data);

    switch (ARM_LPAE_GRANULE(data)) {
        case SZ_4K:
            reg |= ARM_LPAE_TCR_TG0_4K;
            sl++; /* SL0 format is different for 4K granule size */
            break;

        case SZ_16K:
            reg |= ARM_LPAE_TCR_TG0_16K;
            break;

        case SZ_64K:
            reg |= ARM_LPAE_TCR_TG0_64K;
            break;
        default:
            break;
    }

    switch (cfg->oas) {
        case 32:
            reg |= (ARM_LPAE_TCR_PS_32_BIT << ARM_LPAE_TCR_PS_SHIFT);
            break;

        case 36:
            reg |= (ARM_LPAE_TCR_PS_36_BIT << ARM_LPAE_TCR_PS_SHIFT);
            break;

        case 40:
            reg |= (ARM_LPAE_TCR_PS_40_BIT << ARM_LPAE_TCR_PS_SHIFT);
            break;

        case 42:
            reg |= (ARM_LPAE_TCR_PS_42_BIT << ARM_LPAE_TCR_PS_SHIFT);
            break;

        case 44:
            reg |= (ARM_LPAE_TCR_PS_44_BIT << ARM_LPAE_TCR_PS_SHIFT);
            break;

        case 48:
            reg |= (ARM_LPAE_TCR_PS_48_BIT << ARM_LPAE_TCR_PS_SHIFT);
            break;

        default:
            goto out_free_data;
    }

    reg |= (64ULL - cfg->ias) << ARM_LPAE_TCR_T0SZ_SHIFT;
    reg |= (~sl & ARM_LPAE_TCR_SL0_MASK) << ARM_LPAE_TCR_SL0_SHIFT;
    cfg->arm_lpae_s2_cfg.vtcr = reg;

    /* Allocate pgd pages */
    data->pgd                 = __arm_lpae_alloc_pages(data->pgd_size, cfg);

    if (!data->pgd) {
        goto out_free_data;
    }

    /* Ensure the empty pgd is visible before any actual TTBR write */
    arch_smp_wmb();

    rc = vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)data->pgd, &pa);

    if (rc) {
        goto out_free_pgd;
    }

    /* VTTBR */
    cfg->arm_lpae_s2_cfg.vttbr = pa;
    return &data->iop;

out_free_pgd:
    __arm_lpae_free_pages(data->pgd, data->pgd_size, cfg);
out_free_data:
    vmm_free(data);
    return NULL;
}

/**
 * @brief 分配 32 位一级转换（S1）LPAE 页表
 *
 * @details 要求输入地址不超过 32 位、输出地址不超过 40 位，把页大小限制为
 *          4KiB/2MiB/1GiB 后复用 64 位 S1 的分配流程；成功后把 TCR 的 EAE 位置位
 *          并截断为 32 位，得到 32 位格式的 TCR 值。
 *
 * @param[in,out] cfg 页表配置
 * @param[in] cookie IOMMU 驱动私有数据，未使用
 *
 * @return 成功返回页表实例；地址位宽非法或底层分配失败时返回 NULL
 */

static struct io_page_table *arm_32_lpae_alloc_page_table_s1(struct io_page_table_cfg *cfg, void *cookie)
{
    struct io_page_table *iop;

    if (cfg->ias > 32 || cfg->oas > 40) {
        return NULL;
    }

    cfg->pgsize_bitmap &= (SZ_4K | SZ_2M | SZ_1G);
    iop = arm_64_lpae_alloc_page_table_s1(cfg, cookie);

    if (iop) {
        cfg->arm_lpae_s1_cfg.tcr |= ARM_32_LPAE_TCR_EAE;
        cfg->arm_lpae_s1_cfg.tcr &= 0xffffffff;
    }

    return iop;
}

/**
 * @brief 分配 32 位二级转换（S2）LPAE 页表
 *
 * @details 要求输入与输出地址都不超过 40 位，把页大小限制为 4KiB/2MiB/1GiB
 *          后复用 64 位 S2 的分配流程；成功后把 VTCR 截断为 32 位。
 *
 * @param[in,out] cfg 页表配置
 * @param[in] cookie IOMMU 驱动私有数据，未使用
 *
 * @return 成功返回页表实例；地址位宽非法或底层分配失败时返回 NULL
 */

static struct io_page_table *arm_32_lpae_alloc_page_table_s2(struct io_page_table_cfg *cfg, void *cookie)
{
    struct io_page_table *iop;

    if (cfg->ias > 40 || cfg->oas > 40) {
        return NULL;
    }

    cfg->pgsize_bitmap &= (SZ_4K | SZ_2M | SZ_1G);
    iop = arm_64_lpae_alloc_page_table_s2(cfg, cookie);

    if (iop) {
        cfg->arm_lpae_s2_cfg.vtcr &= 0xffffffff;
    }

    return iop;
}

struct io_page_table_init_fns io_page_table_arm_64_lpae_s1_init_fns = {
    .alloc = arm_64_lpae_alloc_page_table_s1,
    .free  = arm_lpae_free_page_table,
};

struct io_page_table_init_fns io_page_table_arm_64_lpae_s2_init_fns = {
    .alloc = arm_64_lpae_alloc_page_table_s2,
    .free  = arm_lpae_free_page_table,
};

struct io_page_table_init_fns io_page_table_arm_32_lpae_s1_init_fns = {
    .alloc = arm_32_lpae_alloc_page_table_s1,
    .free  = arm_lpae_free_page_table,
};

struct io_page_table_init_fns io_page_table_arm_32_lpae_s2_init_fns = {
    .alloc = arm_32_lpae_alloc_page_table_s2,
    .free  = arm_lpae_free_page_table,
};

#ifdef CONFIG_IOMMU_IO_PGTABLE_LPAE_SELFTEST

#include <libs/bitmap.h>
#include <vmm_modules.h>

#define MODULE_DESC      "LPAE IOPGTABLE Selftest"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (1)
#define MODULE_INIT      lpae_selftest_init
#define MODULE_EXIT      lpae_selftest_exit

static struct io_page_table_cfg *cfg_cookie;

/**
 * @brief 自检用的 TLB 全刷回调，仅校验 cookie
 *
 * @param[in] cookie 自检配置指针，必须等于 cfg_cookie
 */

static void dummy_tlb_flush_all(void *cookie)
{
    WARN_ON(cookie != cfg_cookie);
}

/**
 * @brief 自检用的 TLB 范围失效回调，校验 cookie 与长度合法性
 *
 * @details 断言 cookie 与自检配置一致，并断言失效长度与支持的页大小位图有交集。
 *
 * @param[in] iova 失效起始地址，未使用
 * @param[in] size 失效长度
 * @param[in] granule 失效粒度，未使用
 * @param[in] leaf 是否仅末级表项，未使用
 * @param[in] cookie 自检配置指针
 */

static void dummy_tlb_add_flush(physical_addr_t iova, size_t size, size_t granule, bool leaf, void *cookie)
{
    WARN_ON(cookie != cfg_cookie);
    WARN_ON(!(size & cfg_cookie->pgsize_bitmap));
}

/**
 * @brief 自检用的 TLB 同步回调，仅校验 cookie
 *
 * @param[in] cookie 自检配置指针，必须等于 cfg_cookie
 */

static void dummy_tlb_sync(void *cookie)
{
    WARN_ON(cookie != cfg_cookie);
}

static struct iommu_gather_ops dummy_tlb_ops __initdata = {
    .tlb_flush_all = dummy_tlb_flush_all,
    .tlb_add_flush = dummy_tlb_add_flush,
    .tlb_sync      = dummy_tlb_sync,
};

/**
 * @brief 打印页表配置与结构参数，供自检失败时定位问题
 *
 * @details 以错误级别输出 cfg 的页大小位图与 ias，以及遍历层数、pgd 大小、
 *          页粒度位移、每层位数和 pgd 地址。
 *
 * @param[in] ops 页表操作集
 */

static void __init arm_lpae_dump_ops(struct io_page_table_ops *ops)
{
    struct arm_lpae_io_page_table *data = io_page_table_ops_to_data(ops);
    struct io_page_table_cfg      *cfg  = &data->iop.cfg;

    vmm_lerror("selftest", "cfg: pgsize_bitmap 0x%lx, ias %u-bit\n", cfg->pgsize_bitmap, cfg->ias);
    vmm_lerror(
        "selftest",
        "data: %d levels, 0x%zx pgd_size, "
        "%lu pg_shift, %lu bits_per_level, pgd @ %p\n",
        data->levels, data->pgd_size, data->pg_shift, data->bits_per_level, data->pgd);
}

#define __FAIL(ops, i)                                                                                                                               \
    ({                                                                                                                                               \
        vmm_lwarning("selftest", "test failed for fmt idx %d\n", (i));                                                                               \
        arm_lpae_dump_ops(ops);                                                                                                                      \
        selftest_running = FALSE;                                                                                                                    \
        VMM_ERR_FAIL;                                                                                                                                \
    })

/**
 * @brief 针对 64 位 S1/S2 两种格式执行一轮页表自检
 *
 * @details 对每种格式分配页表后依次验证：空表的地址转换必须返回 0；对位图中
 *          每种页大小建立映射、验证重复映射被拒绝且转换结果正确；解除一个最小
 *          页后重新映射并验证；最后整块解除并重新映射验证。每轮结束释放页表。
 *
 * @param[in,out] cfg 自检使用的配置，pgsize_bitmap 会被分配器就地收敛
 *
 * @return 0 表示全部通过；VMM_ERR_NOMEM 表示分配页表失败；VMM_ERR_FAIL 表示
 *         某项检查未通过
 *
 * @note 仅在 CONFIG_IOMMU_IO_PGTABLE_LPAE_SELFTEST 打开时编译。
 */

static int __init arm_lpae_run_tests(struct io_page_table_cfg *cfg)
{
    static const enum io_page_table_fmt fmts[] = {
        ARM_64_LPAE_S1,
        ARM_64_LPAE_S2,
    };

    int                       i, j;
    size_t                    size;
    physical_addr_t           iova;
    struct io_page_table_ops *ops;

    selftest_running = TRUE;

    for (i = 0; i < array_size(fmts); ++i) {
        cfg_cookie = cfg;
        ops        = alloc_io_page_table_ops(fmts[i], cfg, cfg);

        if (!ops) {
            vmm_lerror("selftest", "failed to allocate io page_table ops\n");
            return VMM_ERR_NOMEM;
        }

        /*
         * Initial sanity checks.
         * Empty page tables shouldn't provide any translations.
         */
        if (ops->iova_to_phys(ops, 42)) {
            return __FAIL(ops, i);
        }

        if (ops->iova_to_phys(ops, SZ_1G + 42)) {
            return __FAIL(ops, i);
        }

        if (ops->iova_to_phys(ops, SZ_2G + 42)) {
            return __FAIL(ops, i);
        }

        /*
         * Distinct mappings of different granule sizes.
         */
        iova = 0;
        j    = find_first_bit(&cfg->pgsize_bitmap, BITS_PER_LONG);

        while (j != BITS_PER_LONG) {
            size = 1UL << j;

            if (ops->map(ops, iova, iova, size, VMM_IOMMU_READ | VMM_IOMMU_WRITE | VMM_IOMMU_NOEXEC | VMM_IOMMU_CACHE)) {
                return __FAIL(ops, i);
            }

            /* Overlapping mappings */
            if (!ops->map(ops, iova, iova + size, size, VMM_IOMMU_READ | VMM_IOMMU_NOEXEC)) {
                return __FAIL(ops, i);
            }

            if (ops->iova_to_phys(ops, iova + 42) != (iova + 42)) {
                return __FAIL(ops, i);
            }

            iova += SZ_1G;
            j++;
            j = find_next_bit(&cfg->pgsize_bitmap, BITS_PER_LONG, j);
        }

        /* Partial unmap */
        size = 1UL << __ffs(cfg->pgsize_bitmap);

        if (ops->unmap(ops, SZ_1G + size, size) != size) {
            return __FAIL(ops, i);
        }

        /* Remap of partial unmap */
        if (ops->map(ops, SZ_1G + size, size, size, VMM_IOMMU_READ)) {
            return __FAIL(ops, i);
        }

        if (ops->iova_to_phys(ops, SZ_1G + size + 42) != (size + 42)) {
            return __FAIL(ops, i);
        }

        /* Full unmap */
        iova = 0;
        j    = find_first_bit(&cfg->pgsize_bitmap, BITS_PER_LONG);

        while (j != BITS_PER_LONG) {
            size = 1UL << j;

            if (ops->unmap(ops, iova, size) != size) {
                return __FAIL(ops, i);
            }

            if (ops->iova_to_phys(ops, iova + 42)) {
                return __FAIL(ops, i);
            }

            /* Remap full block */
            if (ops->map(ops, iova, iova, size, VMM_IOMMU_WRITE)) {
                return __FAIL(ops, i);
            }

            if (ops->iova_to_phys(ops, iova + 42) != (iova + 42)) {
                return __FAIL(ops, i);
            }

            iova += SZ_1G;
            j++;
            j = find_next_bit(&cfg->pgsize_bitmap, BITS_PER_LONG, j);
        }

        free_io_page_table_ops(ops);
    }

    selftest_running = false;
    return 0;
}

/**
 * @brief LPAE 页表的完整自检：遍历页大小组合与输入地址宽度组合
 *
 * @details 以 3 种页大小位图组合与 6 种 ias（32/36/40/42/44/48）两两组合，
 *          每种组合调用 arm_lpae_run_tests，并统计通过与失败次数；最后打印汇总。
 *
 * @return 0 表示全部组合通过；VMM_ERR_FAIL 表示至少有一组失败
 */

static int __init arm_lpae_do_selftests(void)
{
    static const uint64_t pgsize[] = {
        SZ_4K | SZ_2M | SZ_1G,
        SZ_16K | SZ_32M,
        SZ_64K | SZ_512M,
    };

    static const uint32_t ias[] = {
        32, 36, 40, 42, 44, 48,
    };

    int                      i, j, pass = 0, fail = 0;
    struct io_page_table_cfg cfg = {
        .tlb = &dummy_tlb_ops,
        .oas = 48,
    };

    for (i = 0; i < array_size(pgsize); ++i) {
        for (j = 0; j < array_size(ias); ++j) {
            cfg.pgsize_bitmap = pgsize[i];
            cfg.ias           = ias[j];
            vmm_linfo("selftest", "pgsize_bitmap 0x%08lx, IAS %u\n", pgsize[i], ias[j]);

            if (arm_lpae_run_tests(&cfg)) {
                fail++;
            } else {
                pass++;
            }
        }
    }

    vmm_linfo("selftest", "completed with %d PASS %d FAIL\n", pass, fail);

    return fail ? VMM_ERR_FAIL : 0;
}

/**
 * @brief 自检模块初始化入口
 *
 * @details 调用 arm_lpae_do_selftests 执行全部检查，并忽略其返回值。
 *
 * @return 恒为 VMM_OK
 */

static int __init lpae_selftest_init(void)
{
    arm_lpae_do_selftests();
    return VMM_OK;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit lpae_selftest_exit(void)
{
    /* Nothing to do here. */
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
#endif
