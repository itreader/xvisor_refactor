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
 * @file io-page_table-arm-v7s.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief CPU-agnostic ARM page table allocator.
 *
 * The source has been largely adapted from Linux
 * drivers/iommu/io-page_table-arm-v7s.c
 *
 * CPU-agnostic ARM page table allocator.
 *
 * ARMv7 Short-descriptor format, supporting
 * - Basic memory attributes
 * - Simplified access permissions (AP[2:1] model)
 * - Backwards-compatible TEX remap
 * - Large pages/supersections (if indicated by the caller)
 *
 * Not supporting:
 * - Legacy access permissions (AP[2:0] model)
 *
 * Almost certainly never supporting:
 * - PXN
 * - Domains
 *
 * Copyright (C) 2014-2015 ARM Limited
 * Copyright (c) 2014-2015 MediaTek Inc.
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

typedef uint32_t arm_v7s_iopte;

static bool selftest_running = FALSE;

struct arm_v7s_io_page_table {
    struct io_page_table iop;

    arm_v7s_iopte *pgd;
};

/* Struct accessors */
#define io_page_table_to_data(x)     container_of((x), struct arm_v7s_io_page_table, iop)

#define io_page_table_ops_to_data(x) io_page_table_to_data(io_page_table_ops_to_page_table(x))

/*
 * We have 32 bits total; 12 bits resolved at level 1, 8 bits at level 2,
 * and 12 bits in a page. With some carefully-chosen coefficients we can
 * hide the ugly inconsistencies behind these macros and at least let the
 * rest of the code pretend to be somewhat sane.
 */
#define ARM_V7S_ADDR_BITS            32
#define _ARM_V7S_LVL_BITS(lvl)       (16 - (lvl) * 4)
#define ARM_V7S_LVL_SHIFT(lvl)       (ARM_V7S_ADDR_BITS - (4 + 8 * (lvl)))
#define ARM_V7S_TABLE_SHIFT          10

#define ARM_V7S_PTES_PER_LVL(lvl)    (1 << _ARM_V7S_LVL_BITS(lvl))
#define ARM_V7S_TABLE_SIZE(lvl)      (ARM_V7S_PTES_PER_LVL(lvl) * sizeof(arm_v7s_iopte))

#define ARM_V7S_BLOCK_SIZE(lvl)      (1UL << ARM_V7S_LVL_SHIFT(lvl))
#define ARM_V7S_LVL_MASK(lvl)        ((uint32_t)(~0U << ARM_V7S_LVL_SHIFT(lvl)))
#define ARM_V7S_TABLE_MASK           ((uint32_t)(~0U << ARM_V7S_TABLE_SHIFT))
#define _ARM_V7S_IDX_MASK(lvl)       (ARM_V7S_PTES_PER_LVL(lvl) - 1)
#define ARM_V7S_LVL_IDX(addr, lvl)                                                                                                                   \
    ({                                                                                                                                               \
        int _l = lvl;                                                                                                                                \
        ((uint32_t)(addr) >> ARM_V7S_LVL_SHIFT(_l)) & _ARM_V7S_IDX_MASK(_l);                                                                         \
    })

/*
 * Large page/supersection entries are effectively a block of 16 page/section
 * entries, along the lines of the LPAE contiguous hint, but all with the
 * same output address. For want of a better common name we'll call them
 * "contiguous" versions of their respective page/section entries here, but
 * noting the distinction (WRT to TLB maintenance) that they represent *one*
 * entry repeated 16 times, not 16 separate entries (as in the LPAE case).
 */
#define ARM_V7S_CONT_PAGES             16

/* PTE type bits: these are all mixed up with XN/PXN bits in most cases */
#define ARM_V7S_PTE_TYPE_TABLE         0x1
#define ARM_V7S_PTE_TYPE_PAGE          0x2
#define ARM_V7S_PTE_TYPE_CONT_PAGE     0x1

#define ARM_V7S_PTE_IS_VALID(pte)      (((pte) & 0x3) != 0)
#define ARM_V7S_PTE_IS_TABLE(pte, lvl) (lvl == 1 && ((pte) & ARM_V7S_PTE_TYPE_TABLE))

/* Page table bits */
#define ARM_V7S_ATTR_XN(lvl)           BIT(4 * (2 - (lvl)))
#define ARM_V7S_ATTR_B                 BIT(2)
#define ARM_V7S_ATTR_C                 BIT(3)
#define ARM_V7S_ATTR_NS_TABLE          BIT(3)
#define ARM_V7S_ATTR_NS_SECTION        BIT(19)

#define ARM_V7S_CONT_SECTION           BIT(18)
#define ARM_V7S_CONT_PAGE_XN_SHIFT     15

/*
 * The attribute bits are consistently ordered*, but occupy bits [17:10] of
 * a level 1 PTE vs. bits [11:4] at level 2. Thus we define the individual
 * fields relative to that 8-bit block, plus a total shift relative to the PTE.
 */
#define ARM_V7S_ATTR_SHIFT(lvl)        (16 - (lvl) * 6)

#define ARM_V7S_ATTR_MASK              0xff
#define ARM_V7S_ATTR_AP0               BIT(0)
#define ARM_V7S_ATTR_AP1               BIT(1)
#define ARM_V7S_ATTR_AP2               BIT(5)
#define ARM_V7S_ATTR_S                 BIT(6)
#define ARM_V7S_ATTR_NG                BIT(7)
#define ARM_V7S_TEX_SHIFT              2
#define ARM_V7S_TEX_MASK               0x7
#define ARM_V7S_ATTR_TEX(val)          (((val) & ARM_V7S_TEX_MASK) << ARM_V7S_TEX_SHIFT)

#define ARM_V7S_ATTR_MTK_4GB           BIT(9) /* MTK extend it for 4GB mode */

/* well, except for TEX on level 2 large pages, of course :( */
#define ARM_V7S_CONT_PAGE_TEX_SHIFT    6
#define ARM_V7S_CONT_PAGE_TEX_MASK     (ARM_V7S_TEX_MASK << ARM_V7S_CONT_PAGE_TEX_SHIFT)

/* Simplified access permissions */
#define ARM_V7S_PTE_AF                 ARM_V7S_ATTR_AP0
#define ARM_V7S_PTE_AP_UNPRIVATE       ARM_V7S_ATTR_AP1
#define ARM_V7S_PTE_AP_RDONLY          ARM_V7S_ATTR_AP2

/* Register bits */
#define ARM_V7S_RGN_NC                 0
#define ARM_V7S_RGN_WBWA               1
#define ARM_V7S_RGN_WT                 2
#define ARM_V7S_RGN_WB                 3

#define ARM_V7S_PRRR_TYPE_DEVICE       1
#define ARM_V7S_PRRR_TYPE_NORMAL       2
#define ARM_V7S_PRRR_TR(n, type)       (((type) & 0x3) << ((n) * 2))
#define ARM_V7S_PRRR_DS0               BIT(16)
#define ARM_V7S_PRRR_DS1               BIT(17)
#define ARM_V7S_PRRR_NS0               BIT(18)
#define ARM_V7S_PRRR_NS1               BIT(19)
#define ARM_V7S_PRRR_NOS(n)            BIT((n) + 24)

#define ARM_V7S_NMRR_IR(n, attr)       (((attr) & 0x3) << ((n) * 2))
#define ARM_V7S_NMRR_OR(n, attr)       (((attr) & 0x3) << ((n) * 2 + 16))

#define ARM_V7S_TTBR_S                 BIT(1)
#define ARM_V7S_TTBR_NOS               BIT(5)
#define ARM_V7S_TTBR_ORGN_ATTR(attr)   (((attr) & 0x3) << 3)
#define ARM_V7S_TTBR_IRGN_ATTR(attr)   ((((attr) & 0x1) << 6) | (((attr) & 0x2) >> 1))

#define ARM_V7S_TCR_PD1                BIT(5)

/**
 * @brief 把页表项中保存的物理地址转换为可访问的虚拟地址
 *
 * @details 表类型表项按 ARM_V7S_TABLE_MASK 取地址，块/页表项按当前级的
 *          ARM_V7S_LVL_MASK 取地址，再通过宿主地址空间映射换算成虚拟地址。
 *
 * @param[in] pte 待解析的页表项
 * @param[in] lvl 该页表项所在层级（1 或 2）
 *
 * @return 成功返回对应的虚拟地址指针；物理地址无法映射时返回 NULL
 */

static arm_v7s_iopte *iopte_deref(arm_v7s_iopte pte, int lvl)
{
    int            rc;
    virtual_addr_t va = 0x0;

    if (ARM_V7S_PTE_IS_TABLE(pte, lvl)) {
        pte &= ARM_V7S_TABLE_MASK;
    } else {
        pte &= ARM_V7S_LVL_MASK(lvl);
    }

    rc = vmm_host_physicalAddr_to_virtualAddr((physical_addr_t)pte, &va);

    if (rc) {
        return NULL;
    }

    return (arm_v7s_iopte *)va;
}

/**
 * @brief 分配并清零一级或二级页表
 *
 * @details 一级表用 vmm_host_alloc_aligned_pages 按表大小对齐分配，二级表用
 *          vmm_host_alloc_pages 分配，其它层级直接返回 NULL；随后按 4 字节
 *          为单位把整张表清零。
 *
 * @param[in] lvl 页表层级，仅支持 1 和 2
 * @param[in] data 页表私有结构，当前实现未使用
 *
 * @return 成功返回页表虚拟地址；层级非法或分配失败返回 NULL
 *
 * @note 属代码现状，本批仅登记不改：分配结果未做空指针检查就执行清零循环，
 *       内存不足时会向地址 0 起始的区域写入。
 */

static void *__arm_v7s_alloc_table(int lvl, struct arm_v7s_io_page_table *data)
{
    size_t         p, size = ARM_V7S_TABLE_SIZE(lvl);
    virtual_addr_t table = 0x0;

    if (lvl == 1) {
        table = vmm_host_alloc_aligned_pages(VMM_SIZE_TO_PAGE(size), ilog2(size), VMM_MEMORY_FLAGS_NORMAL_NOCACHE);
    } else if (lvl == 2) {
        table = vmm_host_alloc_pages(VMM_SIZE_TO_PAGE(size), VMM_MEMORY_FLAGS_NORMAL_NOCACHE);
    } else {
        return NULL;
    }

    for (p = 0; p < (VMM_SIZE_TO_PAGE(size) * VMM_PAGE_SIZE); p += 4) {
        *(uint32_t *)((void *)table + p) = 0x0;
    }

    return (void *)table;
}

/**
 * @brief 释放一级或二级页表占用的宿主页
 *
 * @details 按层级算出表大小，换算成页数后调用 vmm_host_free_pages 归还。
 *
 * @param[in] table 页表虚拟地址
 * @param[in] lvl 页表层级，决定表大小
 * @param[in] data 页表私有结构，未使用
 */

static void __arm_v7s_free_table(void *table, int lvl, struct arm_v7s_io_page_table *data)
{
    size_t size = ARM_V7S_TABLE_SIZE(lvl);

    vmm_host_free_pages((virtual_addr_t)table, VMM_SIZE_TO_PAGE(size));
}

/**
 * @brief 页表项写入后的同步屏障
 *
 * @details 仅执行一次 SMP 写屏障，保证此前的页表项写入对页表遍历器可见。
 *
 * @param[in] ptep 页表项起始地址，未使用
 * @param[in] num_entries 表项个数，未使用
 * @param[in] cfg 页表配置，未使用
 */

static void __arm_v7s_pte_sync(arm_v7s_iopte *ptep, int num_entries, struct io_page_table_cfg *cfg)
{
    arch_smp_wmb();
}

/**
 * @brief 把同一个页表项值写入连续多个表项并同步
 *
 * @param[in] ptep 起始表项指针
 * @param[in] pte 要写入的表项值
 * @param[in] num_entries 连续写入的表项个数
 * @param[in] cfg 页表配置，传给同步函数
 */

static void __arm_v7s_set_pte(arm_v7s_iopte *ptep, arm_v7s_iopte pte, int num_entries, struct io_page_table_cfg *cfg)
{
    int i;

    for (i = 0; i < num_entries; i++) {
        ptep[i] = pte;
    }

    __arm_v7s_pte_sync(ptep, num_entries, cfg);
}

/**
 * @brief 把通用 IOMMU 保护标志转换为 ARMv7 短描述符属性位
 *
 * @details 基础属性置 NG 与 S；非 MMIO 映射使用 TEX=1 的普通内存属性。未设置
 *          IO_PGTABLE_QUIRK_NO_PERMS 时设置 AF 与 AP_UNPRIVATE，缺写权限再加
 *          AP_RDONLY；属性块按层级左移到表项中的位置后再按需设置 XN，MMIO 置
 *          B 位，可缓存置 B|C 位。
 *
 * @param[in] prot VMM_IOMMU_* 保护标志组合
 * @param[in] lvl 目标页表层级（1 或 2）
 * @param[in] cfg 页表配置，用于判断 NO_PERMS quirk
 *
 * @return 尚未填入输出地址的页表项属性值
 */

static arm_v7s_iopte arm_v7s_prot_to_pte(int prot, int lvl, struct io_page_table_cfg *cfg)
{
    bool          ap  = !(cfg->quirks & IO_PGTABLE_QUIRK_NO_PERMS);
    arm_v7s_iopte pte = ARM_V7S_ATTR_NG | ARM_V7S_ATTR_S;

    if (!(prot & VMM_IOMMU_MMIO)) {
        pte |= ARM_V7S_ATTR_TEX(1);
    }

    if (ap) {
        pte |= ARM_V7S_PTE_AF | ARM_V7S_PTE_AP_UNPRIVATE;

        if (!(prot & VMM_IOMMU_WRITE)) {
            pte |= ARM_V7S_PTE_AP_RDONLY;
        }
    }

    pte <<= ARM_V7S_ATTR_SHIFT(lvl);

    if ((prot & VMM_IOMMU_NOEXEC) && ap) {
        pte |= ARM_V7S_ATTR_XN(lvl);
    }

    if (prot & VMM_IOMMU_MMIO) {
        pte |= ARM_V7S_ATTR_B;
    } else if (prot & VMM_IOMMU_CACHE) {
        pte |= ARM_V7S_ATTR_B | ARM_V7S_ATTR_C;
    }

    return pte;
}

/**
 * @brief 从 ARMv7 页表项还原通用 IOMMU 保护标志
 *
 * @details 总是包含读权限；AP_RDONLY 未置位时加写权限；TEX 为 0 视为 MMIO，
 *          否则在 C 位置位时视为可缓存；XN 置位时加不可执行标志。
 *
 * @param[in] pte 待解析的页表项
 * @param[in] lvl 该表项所在层级
 *
 * @return VMM_IOMMU_* 保护标志组合
 */

static int arm_v7s_pte_to_prot(arm_v7s_iopte pte, int lvl)
{
    int           prot = VMM_IOMMU_READ;
    arm_v7s_iopte attr = pte >> ARM_V7S_ATTR_SHIFT(lvl);

    if (!(attr & ARM_V7S_PTE_AP_RDONLY)) {
        prot |= VMM_IOMMU_WRITE;
    }

    if ((attr & (ARM_V7S_TEX_MASK << ARM_V7S_TEX_SHIFT)) == 0) {
        prot |= VMM_IOMMU_MMIO;
    } else if (pte & ARM_V7S_ATTR_C) {
        prot |= VMM_IOMMU_CACHE;
    }

    if (pte & ARM_V7S_ATTR_XN(lvl)) {
        prot |= VMM_IOMMU_NOEXEC;
    }

    return prot;
}

/**
 * @brief 把普通页/节表项转换为连续（contiguous）表项
 *
 * @details 一级：置 CONT_SECTION 位并把类型改为连续节；二级：把 XN 与 TEX 位
 *          搬到连续页规定的 bit15 与 bit6 起的位置，并把类型位改成连续页。
 *
 * @param[in] pte 普通表项
 * @param[in] lvl 表项层级
 *
 * @return 连续表项；层级不支持时原样返回
 */

static arm_v7s_iopte arm_v7s_pte_to_cont(arm_v7s_iopte pte, int lvl)
{
    if (lvl == 1) {
        pte |= ARM_V7S_CONT_SECTION;
    } else if (lvl == 2) {
        arm_v7s_iopte xn  = pte & ARM_V7S_ATTR_XN(lvl);
        arm_v7s_iopte tex = pte & ARM_V7S_CONT_PAGE_TEX_MASK;

        pte ^= xn | tex | ARM_V7S_PTE_TYPE_PAGE;
        pte |= (xn << ARM_V7S_CONT_PAGE_XN_SHIFT) | (tex << ARM_V7S_CONT_PAGE_TEX_SHIFT) | ARM_V7S_PTE_TYPE_CONT_PAGE;
    }

    return pte;
}

/**
 * @brief 把连续表项还原为普通页/节表项
 *
 * @details 与 arm_v7s_pte_to_cont 互为逆操作：一级清除 CONT_SECTION，二级把
 *          bit15 的 XN 与 bit6 起的 TEX 搬回常规位置并恢复页类型。
 *
 * @param[in] pte 连续表项
 * @param[in] lvl 表项层级
 *
 * @return 普通表项；层级不支持时原样返回
 */

static arm_v7s_iopte arm_v7s_cont_to_pte(arm_v7s_iopte pte, int lvl)
{
    if (lvl == 1) {
        pte &= ~ARM_V7S_CONT_SECTION;
    } else if (lvl == 2) {
        arm_v7s_iopte xn  = pte & BIT(ARM_V7S_CONT_PAGE_XN_SHIFT);
        arm_v7s_iopte tex = pte & (ARM_V7S_CONT_PAGE_TEX_MASK << ARM_V7S_CONT_PAGE_TEX_SHIFT);

        pte ^= xn | tex | ARM_V7S_PTE_TYPE_CONT_PAGE;
        pte |= (xn >> ARM_V7S_CONT_PAGE_XN_SHIFT) | (tex >> ARM_V7S_CONT_PAGE_TEX_SHIFT) | ARM_V7S_PTE_TYPE_PAGE;
    }

    return pte;
}

/**
 * @brief 判断页表项是否为连续（大页/超级节）表项
 *
 * @details 一级仅在非表类型时检查 CONT_SECTION 位；二级则只要类型位不是普通页
 *          即视为连续页。
 *
 * @param[in] pte 待判断的页表项
 * @param[in] lvl 表项层级
 *
 * @return TRUE 表示连续表项，FALSE 表示普通表项
 */

static bool arm_v7s_pte_is_cont(arm_v7s_iopte pte, int lvl)
{
    if (lvl == 1 && !ARM_V7S_PTE_IS_TABLE(pte, lvl)) {
        return pte & ARM_V7S_CONT_SECTION;
    } else if (lvl == 2) {
        return !(pte & ARM_V7S_PTE_TYPE_PAGE);
    }

    return FALSE;
}

static int __arm_v7s_unmap(struct arm_v7s_io_page_table *, physical_addr_t, size_t, int, arm_v7s_iopte *);

/**
 * @brief 在指定层级为一段 IOVA 安装叶表项
 *
 * @details 先逐个检查待写入位置：若已有下级表表项，则以该段起始地址递归 unmap
 *          并释放旧表，以便改写成块表项；若已有其它有效表项则认为是重复映射并
 *          返回 VMM_ERR_EXIST。随后按 prot 生成属性，置页类型、按 quirk 加 NS
 *          与 MTK 4GB 位，多表项时转成连续表项并填入输出地址，最后批量写入。
 *
 * @param[in] data 页表私有结构
 * @param[in] iova 映射起始 IOVA，仅用于递归 unmap 与索引计算
 * @param[in] paddr 映射起始物理地址
 * @param[in] prot VMM_IOMMU_* 保护标志
 * @param[in] lvl 安装表项的层级
 * @param[in] num_entries 连续安装的表项个数
 * @param[in] ptep 首个表项位置
 *
 * @return 0 表示成功；VMM_ERR_INVALID 表示旧表释放失败；VMM_ERR_EXIST 表示
 *         目标表项已被占用
 */

static int arm_v7s_init_pte(
    struct arm_v7s_io_page_table *data, physical_addr_t iova, physical_addr_t paddr, int prot, int lvl, int num_entries, arm_v7s_iopte *ptep)
{
    struct io_page_table_cfg *cfg = &data->iop.cfg;
    arm_v7s_iopte             pte = arm_v7s_prot_to_pte(prot, lvl, cfg);
    int                       i;

    for (i = 0; i < num_entries; i++) {
        if (ARM_V7S_PTE_IS_TABLE(ptep[i], lvl)) {
            /*
             * We need to unmap and free the old table before
             * overwriting it with a block entry.
             */
            arm_v7s_iopte *tblp;
            size_t         size = ARM_V7S_BLOCK_SIZE(lvl);

            tblp                = ptep - ARM_V7S_LVL_IDX(iova, lvl);

            if (WARN_ON(__arm_v7s_unmap(data, iova + i * size, size, lvl, tblp) != size)) {
                return VMM_ERR_INVALID;
            }
        } else if (ptep[i]) {
            /* We require an unmap first */
            WARN_ON(!selftest_running);
            return VMM_ERR_EXIST;
        }
    }

    pte |= ARM_V7S_PTE_TYPE_PAGE;

    if (lvl == 1 && (cfg->quirks & IO_PGTABLE_QUIRK_ARM_NS)) {
        pte |= ARM_V7S_ATTR_NS_SECTION;
    }

    if (cfg->quirks & IO_PGTABLE_QUIRK_ARM_MTK_4GB) {
        pte |= ARM_V7S_ATTR_MTK_4GB;
    }

    if (num_entries > 1) {
        pte = arm_v7s_pte_to_cont(pte, lvl);
    }

    pte |= paddr & ARM_V7S_LVL_MASK(lvl);

    __arm_v7s_set_pte(ptep, pte, num_entries, cfg);
    return 0;
}

/**
 * @brief 递归建立 IOVA 到物理地址的映射
 *
 * @details 按 size 与当前层块大小的比值算出可安装的表项数：大于 0 时直接在本层
 *          安装叶表项；否则（size 小于本层块大小）在 lvl 为 2 时视为错误，否则
 *          取下一级表：表项为空则分配新表、把其物理地址连同表类型位写入父表项，
 *          已存在则解析出表指针，然后递归到下一层。
 *
 * @param[in] data 页表私有结构
 * @param[in] iova 映射起始 IOVA
 * @param[in] paddr 映射起始物理地址
 * @param[in] size 映射长度
 * @param[in] prot VMM_IOMMU_* 保护标志
 * @param[in] lvl 当前层级
 * @param[in] ptep 当前层的表项基址
 *
 * @return 0 表示成功；VMM_ERR_NOMEM 表示分配下级表失败；VMM_ERR_INVALID 表示
 *         在末级仍无法安装表项或父表项初始化失败
 */

static int __arm_v7s_map(
    struct arm_v7s_io_page_table *data, physical_addr_t iova, physical_addr_t paddr, size_t size, int prot, int lvl, arm_v7s_iopte *ptep)
{
    int                       rc;
    physical_addr_t           pa;
    struct io_page_table_cfg *cfg = &data->iop.cfg;
    arm_v7s_iopte             pte, *cptep;
    int                       num_entries = size >> ARM_V7S_LVL_SHIFT(lvl);

    /* Find our entry at the current level */
    ptep += ARM_V7S_LVL_IDX(iova, lvl);

    /* If we can install a leaf entry at this level, then do so */
    if (num_entries) {
        return arm_v7s_init_pte(data, iova, paddr, prot, lvl, num_entries, ptep);
    }

    /* We can't allocate tables at the final level */
    if (WARN_ON(lvl == 2)) {
        return VMM_ERR_INVALID;
    }

    /* Grab a pointer to the next level */
    pte = *ptep;

    if (!pte) {
        cptep = __arm_v7s_alloc_table(lvl + 1, data);

        if (!cptep) {
            return VMM_ERR_NOMEM;
        }

        rc = vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)cptep, &pa);
        BUG_ON(rc);

        pte = ((arm_v7s_iopte)pa) | ARM_V7S_PTE_TYPE_TABLE;

        if (cfg->quirks & IO_PGTABLE_QUIRK_ARM_NS) {
            pte |= ARM_V7S_ATTR_NS_TABLE;
        }

        __arm_v7s_set_pte(ptep, pte, 1, cfg);
    } else {
        cptep = iopte_deref(pte, lvl);
    }

    /* Rinse, repeat */
    return __arm_v7s_map(data, iova, paddr, size, prot, lvl + 1, cptep);
}

/**
 * @brief 页表操作集的 map 回调
 *
 * @details 若 prot 既无读也无写权限则不做任何映射直接返回 0；否则从一级表开始
 *          递归建立映射。完成后若配置了 IO_PGTABLE_QUIRK_TLBI_ON_MAP，则以
 *          4KiB 粒度登记并提交一次 TLB 失效，否则只执行 SMP 写屏障。
 *
 * @param[in] ops 页表操作集
 * @param[in] iova 映射起始 IOVA
 * @param[in] paddr 映射起始物理地址
 * @param[in] size 映射长度，必须按页对齐
 * @param[in] prot VMM_IOMMU_* 保护标志
 *
 * @return 0 表示成功或无权限可映射；否则为递归建表过程的错误码
 */

static int arm_v7s_map(struct io_page_table_ops *ops, physical_addr_t iova, physical_addr_t paddr, size_t size, int prot)
{
    struct arm_v7s_io_page_table *data = io_page_table_ops_to_data(ops);
    struct io_page_table         *iop  = &data->iop;
    int                           ret;

    /* If no access, then nothing to do */
    if (!(prot & (VMM_IOMMU_READ | VMM_IOMMU_WRITE))) {
        return 0;
    }

    ret = __arm_v7s_map(data, iova, paddr, size, prot, 1, data->pgd);

    /*
     * Synchronise all PTE updates for the new mapping before there's
     * a chance for anything to kick off a table walk for the new iova.
     */
    if (iop->cfg.quirks & IO_PGTABLE_QUIRK_TLBI_ON_MAP) {
        io_page_table_tlb_add_flush(iop, iova, size, ARM_V7S_BLOCK_SIZE(2), FALSE);
        io_page_table_tlb_sync(iop);
    } else {
        arch_smp_wmb();
    }

    return ret;
}

/**
 * @brief 释放整套 ARMv7 短描述符页表
 *
 * @details 遍历一级表的每个表项，对表类型表项解析出二级表并释放；随后释放一级
 *          表本身，最后释放页表私有结构。
 *
 * @param[in] iop 由 arm_v7s_alloc_page_table 返回的页表实例
 */

static void arm_v7s_free_page_table(struct io_page_table *iop)
{
    struct arm_v7s_io_page_table *data = io_page_table_to_data(iop);
    int                           i;

    for (i = 0; i < ARM_V7S_PTES_PER_LVL(1); i++) {
        arm_v7s_iopte pte = data->pgd[i];

        if (ARM_V7S_PTE_IS_TABLE(pte, 1)) {
            __arm_v7s_free_table(iopte_deref(pte, 1), 2, data);
        }
    }

    __arm_v7s_free_table(data->pgd, 1, data);
    vmm_free(data);
}

/**
 * @brief 把连续表项拆成 16 个独立的普通表项
 *
 * @details 把 ptep 回退到 16 表项组的起始位置，取出连续表项并还原为普通表项，
 *          然后按块大小递增写入 16 个表项，同步后对该组覆盖的整段范围登记并
 *          提交 TLB 失效。
 *
 * @param[in] data 页表私有结构
 * @param[in] iova 触发拆分的 IOVA
 * @param[in] idx 该 IOVA 在当前层的表项索引
 * @param[in] lvl 表项层级
 * @param[in] ptep 当前层表项基址（已含 idx）
 */

static void arm_v7s_split_cont(struct arm_v7s_io_page_table *data, physical_addr_t iova, int idx, int lvl, arm_v7s_iopte *ptep)
{
    struct io_page_table *iop = &data->iop;
    arm_v7s_iopte         pte;
    size_t                size = ARM_V7S_BLOCK_SIZE(lvl);
    int                   i;

    ptep -= idx & (ARM_V7S_CONT_PAGES - 1);
    pte = arm_v7s_cont_to_pte(*ptep, lvl);

    for (i = 0; i < ARM_V7S_CONT_PAGES; i++) {
        ptep[i] = pte;
        pte += size;
    }

    __arm_v7s_pte_sync(ptep, ARM_V7S_CONT_PAGES, &iop->cfg);

    size *= ARM_V7S_CONT_PAGES;
    io_page_table_tlb_add_flush(iop, iova, size, size, TRUE);
    io_page_table_tlb_sync(iop);
}

/**
 * @brief 拆分超级节表项并只解除其中一段的映射
 *
 * @details 取出超级节的保护属性与输出地址，按 size 遍历整个 1MiB 节范围；跳过
 *          本次要解除的段，其余各段借助栈上临时表项数组构造出指向二级表的
 *          表项指针，递归调用 __arm_v7s_map 重新映射为小页。全部成功后把临时
 *          表项写回父表项，并登记整节的 TLB 失效。
 *
 * @param[in] data 页表私有结构
 * @param[in] iova 要解除映射的 IOVA
 * @param[in] size 要解除映射的长度
 * @param[in] ptep 超级节表项位置
 *
 * @return 成功返回已解除的字节数 size；重新映射失败返回 0 表示未解除
 */

static int arm_v7s_split_block_unmap(struct arm_v7s_io_page_table *data, physical_addr_t iova, size_t size, arm_v7s_iopte *ptep)
{
    physical_addr_t block_start, block_end, block_size;
    physical_addr_t block_paddr;
    arm_v7s_iopte   table = 0;
    int             prot  = arm_v7s_pte_to_prot(*ptep, 1);

    block_size            = ARM_V7S_BLOCK_SIZE(1);
    block_start           = iova & ARM_V7S_LVL_MASK(1);
    block_end             = block_start + ARM_V7S_BLOCK_SIZE(1);
    block_paddr           = *ptep & ARM_V7S_LVL_MASK(1);

    for (; block_start < block_end; block_start += size, block_paddr += size) {
        arm_v7s_iopte *tablep;

        /* Unmap! */
        if (block_start == iova) {
            continue;
        }

        /* __arm_v7s_map expects a pointer to the start of the table */
        tablep = &table - ARM_V7S_LVL_IDX(block_start, 1);

        if (__arm_v7s_map(data, block_start, block_paddr, size, prot, 1, tablep) < 0) {
            if (table) {
                /* Free the table we allocated */
                tablep = iopte_deref(table, 1);
                __arm_v7s_free_table(tablep, 2, data);
            }

            return 0; /* Bytes unmapped */
        }
    }

    __arm_v7s_set_pte(ptep, table, 1, &data->iop.cfg);
    iova &= ~(block_size - 1);
    io_page_table_tlb_add_flush(&data->iop, iova, block_size, block_size, TRUE);
    return size;
}

/**
 * @brief 递归解除 IOVA 映射
 *
 * @details 先取出本层覆盖该范围的表项副本并校验有效性；若是只覆盖单个表项的
 *          连续表项则先拆分成 16 个普通表项。随后分三种情况：本层正好覆盖该
 *          范围时批量清零表项，对表类型表项登记部分表遍历失效后递归释放下级表，
 *          对叶表项登记整块失效并返回 size；若本层是超级节且 size 更小，则调用
 *          arm_v7s_split_block_unmap 拆分后部分解除；否则继续向下一层递归。
 *
 * @param[in] data 页表私有结构
 * @param[in] iova 起始 IOVA
 * @param[in] size 解除长度
 * @param[in] lvl 当前层级
 * @param[in] ptep 当前层表项基址
 *
 * @return 已解除的字节数；层级非法或表项无效时返回 0
 */

static int __arm_v7s_unmap(struct arm_v7s_io_page_table *data, physical_addr_t iova, size_t size, int lvl, arm_v7s_iopte *ptep)
{
    arm_v7s_iopte         pte[ARM_V7S_CONT_PAGES];
    struct io_page_table *iop = &data->iop;
    int                   idx, i = 0, num_entries = size >> ARM_V7S_LVL_SHIFT(lvl);

    /* Something went horribly wrong and we ran out of page table */
    if (WARN_ON(lvl > 2)) {
        return 0;
    }

    idx = ARM_V7S_LVL_IDX(iova, lvl);
    ptep += idx;

    do {
        if (WARN_ON(!ARM_V7S_PTE_IS_VALID(ptep[i]))) {
            return 0;
        }

        pte[i] = ptep[i];
    } while (++i < num_entries);

    /*
     * If we've hit a contiguous 'large page' entry at this level, it
     * needs splitting first, unless we're unmapping the whole lot.
     */
    if (num_entries <= 1 && arm_v7s_pte_is_cont(pte[0], lvl)) {
        arm_v7s_split_cont(data, iova, idx, lvl, ptep);
    }

    /* If the size matches this level, we're in the right place */
    if (num_entries) {
        size_t block_size = ARM_V7S_BLOCK_SIZE(lvl);

        __arm_v7s_set_pte(ptep, 0, num_entries, &iop->cfg);

        for (i = 0; i < num_entries; i++) {
            if (ARM_V7S_PTE_IS_TABLE(pte[i], lvl)) {
                /* Also flush any partial walks */
                io_page_table_tlb_add_flush(iop, iova, block_size, ARM_V7S_BLOCK_SIZE(lvl + 1), FALSE);
                io_page_table_tlb_sync(iop);
                ptep = iopte_deref(pte[i], lvl);
                __arm_v7s_free_table(ptep, lvl + 1, data);
            } else {
                io_page_table_tlb_add_flush(iop, iova, block_size, block_size, TRUE);
            }

            iova += block_size;
        }

        return size;
    } else if (lvl == 1 && !ARM_V7S_PTE_IS_TABLE(pte[0], lvl)) {
        /*
         * Insert a table at the next level to map the old region,
         * minus the part we want to unmap
         */
        return arm_v7s_split_block_unmap(data, iova, size, ptep);
    }

    /* Keep on walkin' */
    ptep = iopte_deref(pte[0], lvl);
    return __arm_v7s_unmap(data, iova, size, lvl + 1, ptep);
}

/**
 * @brief 页表操作集的 unmap 回调
 *
 * @details 从一级表开始递归解除映射；只要有实际解除的表项，就提交一次 TLB
 *          同步。
 *
 * @param[in] ops 页表操作集
 * @param[in] iova 起始 IOVA
 * @param[in] size 解除长度
 *
 * @return 实际解除的字节数，0 表示没有解除任何映射
 */

static int arm_v7s_unmap(struct io_page_table_ops *ops, physical_addr_t iova, size_t size)
{
    struct arm_v7s_io_page_table *data = io_page_table_ops_to_data(ops);
    size_t                        unmapped;

    unmapped = __arm_v7s_unmap(data, iova, size, 1, data->pgd);

    if (unmapped) {
        io_page_table_tlb_sync(&data->iop);
    }

    return unmapped;
}

/**
 * @brief 页表操作集的 IOVA 到物理地址转换回调
 *
 * @details 从一级表开始逐层跟随表类型表项直到叶表项；表项无效返回 0，否则用
 *          该层的地址掩码取出输出地址，再拼上 IOVA 中未被掩码覆盖的低位；
 *          连续表项的掩码需再放大 16 倍。
 *
 * @param[in] ops 页表操作集
 * @param[in] iova 待转换的 IOVA
 *
 * @return 对应的物理地址；未建立映射时返回 0
 */

static physical_addr_t arm_v7s_iova_to_phys(struct io_page_table_ops *ops, physical_addr_t iova)
{
    struct arm_v7s_io_page_table *data = io_page_table_ops_to_data(ops);
    arm_v7s_iopte                *ptep = data->pgd, pte;
    int                           lvl  = 0;
    uint32_t                      mask;

    do {
        pte  = ptep[ARM_V7S_LVL_IDX(iova, ++lvl)];
        ptep = iopte_deref(pte, lvl);
    } while (ARM_V7S_PTE_IS_TABLE(pte, lvl));

    if (!ARM_V7S_PTE_IS_VALID(pte)) {
        return 0;
    }

    mask = ARM_V7S_LVL_MASK(lvl);

    if (arm_v7s_pte_is_cont(pte, lvl)) {
        mask *= ARM_V7S_CONT_PAGES;
    }

    return (pte & mask) | (iova & ~mask);
}

/**
 * @brief 分配一套 ARMv7 短描述符页表
 *
 * @details 校验输入/输出地址位宽不超过 32 位、quirks 只包含受支持的四种组合，
 *          并且启用 MTK 4GB quirk 时必须同时启用 NO_PERMS。通过后分配私有结构，
 *          安装 map/unmap/iova_to_phys 回调并保存配置副本，随后把 pgsize_bitmap
 *          限制在 4KiB/64KiB/1MiB/16MiB 之内，填写 TCR（禁用 TTBR1）、PRRR 与
 *          NMRR 的 TEX 重映射属性，分配并清零一级表，最后把一级表的物理地址
 *          连同共享性、cache 属性写入 TTBR0，TTBR1 置 0。
 *
 * @param[in,out] cfg 页表配置，返回时 pgsize_bitmap 与 arm_v7s_cfg 已被填充
 * @param[in] cookie IOMMU 驱动私有数据，未使用
 *
 * @return 成功返回页表实例；参数或 quirk 不受支持、内存分配失败时返回 NULL
 */

static struct io_page_table *arm_v7s_alloc_page_table(struct io_page_table_cfg *cfg, void *cookie)
{
    int                           rc;
    physical_addr_t               pa;
    struct arm_v7s_io_page_table *data;

    if (cfg->ias > ARM_V7S_ADDR_BITS || cfg->oas > ARM_V7S_ADDR_BITS) {
        return NULL;
    }

    if (cfg->quirks & ~(IO_PGTABLE_QUIRK_ARM_NS | IO_PGTABLE_QUIRK_NO_PERMS | IO_PGTABLE_QUIRK_TLBI_ON_MAP | IO_PGTABLE_QUIRK_ARM_MTK_4GB)) {
        return NULL;
    }

    /* If ARM_MTK_4GB is enabled, the NO_PERMS is also expected. */
    if (cfg->quirks & IO_PGTABLE_QUIRK_ARM_MTK_4GB && !(cfg->quirks & IO_PGTABLE_QUIRK_NO_PERMS)) {
        return NULL;
    }

    data = vmm_zalloc(sizeof(*data));

    if (!data) {
        return NULL;
    }

    data->iop.ops = (struct io_page_table_ops){
        .map          = arm_v7s_map,
        .unmap        = arm_v7s_unmap,
        .iova_to_phys = arm_v7s_iova_to_phys,
    };

    /* We have to do this early for __arm_v7s_alloc_table to work... */
    data->iop.cfg = *cfg;

    /*
     * Unless the IOMMU driver indicates supersection support by
     * having SZ_16M set in the initial bitmap, they won't be used.
     */
    cfg->pgsize_bitmap &= SZ_4K | SZ_64K | SZ_1M | SZ_16M;

    /* TCR: T0SZ=0, disable TTBR1 */
    cfg->arm_v7s_cfg.tcr  = ARM_V7S_TCR_PD1;

    /*
     * TEX remap: the indices used map to the closest equivalent types
     * under the non-TEX-remap interpretation of those attribute bits,
     * excepting various implementation-defined aspects of shareability.
     */
    cfg->arm_v7s_cfg.prrr = ARM_V7S_PRRR_TR(1, ARM_V7S_PRRR_TYPE_DEVICE) | ARM_V7S_PRRR_TR(4, ARM_V7S_PRRR_TYPE_NORMAL) |
                            ARM_V7S_PRRR_TR(7, ARM_V7S_PRRR_TYPE_NORMAL) | ARM_V7S_PRRR_DS0 | ARM_V7S_PRRR_DS1 | ARM_V7S_PRRR_NS1 |
                            ARM_V7S_PRRR_NOS(7);
    cfg->arm_v7s_cfg.nmrr = ARM_V7S_NMRR_IR(7, ARM_V7S_RGN_WBWA) | ARM_V7S_NMRR_OR(7, ARM_V7S_RGN_WBWA);

    /* Looking good; allocate a pgd */
    data->pgd             = __arm_v7s_alloc_table(1, data);

    if (!data->pgd) {
        goto out_free_data;
    }

    /* Ensure the empty pgd is visible before any actual TTBR write */
    arch_smp_wmb();

    rc = vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)data->pgd, &pa);
    BUG_ON(rc);

    /* TTBRs */
    cfg->arm_v7s_cfg.ttbr[0] =
        ((arm_v7s_iopte)pa) | ARM_V7S_TTBR_S | ARM_V7S_TTBR_NOS | ARM_V7S_TTBR_IRGN_ATTR(ARM_V7S_RGN_NC) | ARM_V7S_TTBR_ORGN_ATTR(ARM_V7S_RGN_NC);
    cfg->arm_v7s_cfg.ttbr[1] = 0;
    return &data->iop;

out_free_data:
    vmm_free(data);
    return NULL;
}

struct io_page_table_init_fns io_page_table_arm_v7s_init_fns = {
    .alloc = arm_v7s_alloc_page_table,
    .free  = arm_v7s_free_page_table,
};

#ifdef CONFIG_IOMMU_IO_PGTABLE_ARMV7S_SELFTEST

#include <libs/bitmap.h>
#include <vmm_modules.h>

#define MODULE_DESC      "ARMv7s IOPGTABLE Selftest"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (1)
#define MODULE_INIT      arm_v7s_selftest_init
#define MODULE_EXIT      arm_v7s_selftest_exit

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
 * @param[in] leaf 是否仅失效末级表项，未使用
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

static struct iommu_gather_ops dummy_tlb_ops = {
    .tlb_flush_all = dummy_tlb_flush_all,
    .tlb_add_flush = dummy_tlb_add_flush,
    .tlb_sync      = dummy_tlb_sync,
};

#define __FAIL(ops)                                                                                                                                  \
    ({                                                                                                                                               \
        vmm_lwarning("selftest", "arm-v7s failed\n");                                                                                                \
        selftest_running = FALSE;                                                                                                                    \
        VMM_ERR_FAIL;                                                                                                                                \
    })

/**
 * @brief ARMv7s 页表分配器的自检流程
 *
 * @details 以 32 位地址宽度、NS quirk 与 4KiB/64KiB/1MiB/16MiB 页大小位图构造
 *          配置，分配页表后依次验证：空表的 IOVA 转换必须失败；对每种页大小
 *          建立映射、检查重复映射被拒绝以及转换结果正确；部分解除映射后重映射
 *          仍能正确转换；最后整块解除并重映射验证。
 *
 * @return 0 表示全部自检通过；VMM_ERR_INVALID 表示页表分配失败；
 *         VMM_ERR_FAIL 表示某项检查未通过（内部宏 __FAIL 返回）
 *
 * @note 仅在 CONFIG_IOMMU_IO_PGTABLE_ARMV7S_SELFTEST 打开时编译。
 */

static int __init arm_v7s_do_selftests(void)
{
    struct io_page_table_ops *ops;
    struct io_page_table_cfg  cfg = {
         .tlb           = &dummy_tlb_ops,
         .oas           = 32,
         .ias           = 32,
         .quirks        = IO_PGTABLE_QUIRK_ARM_NS,
         .pgsize_bitmap = SZ_4K | SZ_64K | SZ_1M | SZ_16M,
    };
    uint32_t iova, size, iova_start;
    uint32_t i, loopnr = 0;

    selftest_running = TRUE;

    cfg_cookie       = &cfg;

    ops              = alloc_io_page_table_ops(ARM_V7S, &cfg, &cfg);

    if (!ops) {
        vmm_lerror("selftest", "arm-v7s failed to allocate io page_table ops\n");
        return VMM_ERR_INVALID;
    }

    /*
     * Initial sanity checks.
     * Empty page tables shouldn't provide any translations.
     */
    if (ops->iova_to_phys(ops, 42)) {
        return __FAIL(ops);
    }

    if (ops->iova_to_phys(ops, SZ_1G + 42)) {
        return __FAIL(ops);
    }

    if (ops->iova_to_phys(ops, SZ_2G + 42)) {
        return __FAIL(ops);
    }

    /*
     * Distinct mappings of different granule sizes.
     */
    iova = 0;
    i    = find_first_bit(&cfg.pgsize_bitmap, BITS_PER_LONG);

    while (i != BITS_PER_LONG) {
        size = 1UL << i;

        if (ops->map(ops, iova, iova, size, VMM_IOMMU_READ | VMM_IOMMU_WRITE | VMM_IOMMU_NOEXEC | VMM_IOMMU_CACHE)) {
            return __FAIL(ops);
        }

        /* Overlapping mappings */
        if (!ops->map(ops, iova, iova + size, size, VMM_IOMMU_READ | VMM_IOMMU_NOEXEC)) {
            return __FAIL(ops);
        }

        if (ops->iova_to_phys(ops, iova + 42) != (iova + 42)) {
            return __FAIL(ops);
        }

        iova += SZ_16M;
        i++;
        i = find_next_bit(&cfg.pgsize_bitmap, BITS_PER_LONG, i);
        loopnr++;
    }

    /* Partial unmap */
    i    = 1;
    size = 1UL << __ffs(cfg.pgsize_bitmap);

    while (i < loopnr) {
        iova_start = i * SZ_16M;

        if (ops->unmap(ops, iova_start + size, size) != size) {
            return __FAIL(ops);
        }

        /* Remap of partial unmap */
        if (ops->map(ops, iova_start + size, size, size, VMM_IOMMU_READ)) {
            return __FAIL(ops);
        }

        if (ops->iova_to_phys(ops, iova_start + size + 42) != (size + 42)) {
            return __FAIL(ops);
        }

        i++;
    }

    /* Full unmap */
    iova = 0;
    i    = find_first_bit(&cfg.pgsize_bitmap, BITS_PER_LONG);

    while (i != BITS_PER_LONG) {
        size = 1UL << i;

        if (ops->unmap(ops, iova, size) != size) {
            return __FAIL(ops);
        }

        if (ops->iova_to_phys(ops, iova + 42)) {
            return __FAIL(ops);
        }

        /* Remap full block */
        if (ops->map(ops, iova, iova, size, VMM_IOMMU_WRITE)) {
            return __FAIL(ops);
        }

        if (ops->iova_to_phys(ops, iova + 42) != (iova + 42)) {
            return __FAIL(ops);
        }

        iova += SZ_16M;
        i++;
        i = find_next_bit(&cfg.pgsize_bitmap, BITS_PER_LONG, i);
    }

    free_io_page_table_ops(ops);

    selftest_running = FALSE;

    vmm_linfo("selftest", "arm-v7s ok\n");
    return 0;
}

/**
 * @brief 自检模块初始化入口
 *
 * @details 调用 arm_v7s_do_selftests 执行全部检查，并忽略其返回值。
 *
 * @return 恒为 VMM_OK
 */

static int __init arm_v7s_selftest_init(void)
{
    arm_v7s_do_selftests();
    return VMM_OK;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit arm_v7s_selftest_exit(void)
{
    /* Nothing to do here. */
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
#endif
