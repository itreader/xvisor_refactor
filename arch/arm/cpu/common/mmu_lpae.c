/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file mmu_lpae.c
 * @author Anup Patel (anup@brainfault.org)
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief LPAE（长物理地址扩展）ARM 处理器 MMU 的实现
 *
 * @details 实现通用 MMU 框架所需的架构相关回调，基于 ARM 长描述符格式
 *          （Large Physical Address Extension 页表），包括页表对齐与
 *          层级计算、页表项（PTE）编解码、缓存属性与访问权限设置、
 *          第一阶段/第二阶段 TLB 刷新、硬件地址转换测试（AT 指令）
 *          以及第二阶段页表切换。
 *
 * @note 框架层级编号与硬件层级相反：框架 level 0 为最后一级，
 *       对应硬件 TTBL Level 3（4KiB 页）；level 2 对应根表
 *       TTBL Level 1。
 */

#include <generic_mmu.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_host_address_space.h>
#include <vmm_smp.h>
#include <vmm_types.h>

/**
 * @brief 获取页表的最小对齐阶数
 *
 * @param stage MMU 阶段（当前未使用，所有阶段均按 4KiB 页对齐）
 * @return 页表最小对齐阶数（TTBL Level 3 块位移，即 4KiB）
 */
int arch_mmu_page_table_min_align_order(int stage)
{
    return TTBL_L3_BLOCK_SHIFT;
}

/**
 * @brief 获取指定阶段、指定层级页表的对齐阶数
 *
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @return 页表对齐阶数；LPAE 各层级页表均为 4KiB
 */
int arch_mmu_page_table_align_order(int stage, int level)
{
    return TTBL_L3_BLOCK_SHIFT;
}

/**
 * @brief 获取指定阶段、指定层级页表的大小阶数
 *
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @return 页表大小阶数；LPAE 各层级页表均为 4KiB（1 项 8 字节 × 512 项）
 */
int arch_mmu_page_table_size_order(int stage, int level)
{
    return TTBL_L3_BLOCK_SHIFT;
}

/**
 * @brief 刷新第二阶段（Guest 阶段）的 TLB 表项
 *
 * @param remote 是否刷新远端 CPU（当前未使用，仅刷新本 CPU）
 * @param use_vmid 是否按 VMID 过滤（当前未使用）
 * @param vmid 虚拟机标识（当前未使用）
 * @param gpa 需要失效的客户机物理地址（仅按该单个地址刷新）
 * @param gsz 需要刷新的地址范围大小（当前未使用）
 *
 * @details 通过 cpu_invalid_ipa_guest_tlb() 使指定中间物理地址（IPA）
 *          对应的 Guest TLB 表项失效。
 */
void arch_mmu_stage2_tlbflush(bool remote, bool use_vmid, uint32_t vmid, physical_addr_t gpa, physical_size_t gsz)
{
    cpu_invalid_ipa_guest_tlb(gpa);
}

/**
 * @brief 刷新第一阶段（Hypervisor 阶段）的 TLB 表项
 *
 * @param remote 是否刷新远端 CPU（当前未使用，仅刷新本 CPU）
 * @param use_asid 是否按 ASID 过滤（当前未使用）
 * @param asid 地址空间标识（当前未使用）
 * @param va 需要失效的虚拟地址（仅按该单个地址刷新）
 * @param size 需要刷新的地址范围大小（当前未使用）
 *
 * @details 通过 cpu_invalid_va_hypervisor_tlb() 使指定虚拟地址对应的
 *          Hypervisor TLB 表项失效。
 */
void arch_mmu_stage1_tlbflush(bool remote, bool use_asid, uint32_t asid, virtual_addr_t va, virtual_size_t size)
{
    cpu_invalid_va_hypervisor_tlb(va);
}

/**
 * @brief 判断给定大小是否为合法的块映射大小
 *
 * @param size 待检查的映射大小（字节）
 * @return 大小等于 L0/L1/L2/L3 任一层级块大小时返回 TRUE，否则返回 FALSE
 */
bool arch_mmu_valid_block_size(physical_size_t size)
{
    if ((size == TTBL_L0_BLOCK_SIZE) || (size == TTBL_L1_BLOCK_SIZE) || (size == TTBL_L2_BLOCK_SIZE) || (size == TTBL_L3_BLOCK_SIZE)) {
        return TRUE;
    }

    return FALSE;
}

/**
 * @brief 获取指定阶段页表的起始（根）层级
 *
 * @param stage MMU 阶段（当前未使用，两个阶段起始层级相同）
 * @return 起始层级，固定为 2（对应硬件 TTBL Level 1 根表，
 *         39 位输入地址、共 3 级查表）
 */
int arch_mmu_start_level(int stage)
{
    return 2;
}

/**
 * @brief 获取指定层级块映射的大小
 *
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级（框架编号，level 0 为最后一级，与硬件层级相反）
 * @return 该层级块的大小（字节）：level 0/1/2/3 分别对应硬件
 *         L3（4KiB）/L2（2MiB）/L1（1GiB）/L0（1TiB）；层级非法时按 L3 返回
 */
physical_size_t arch_mmu_level_block_size(int stage, int level)
{
    switch (level) {
        case 0:
            return TTBL_L3_BLOCK_SIZE;

        case 1:
            return TTBL_L2_BLOCK_SIZE;

        case 2:
            return TTBL_L1_BLOCK_SIZE;

        case 3:
            return TTBL_L0_BLOCK_SIZE;

        default:
            break;
    };

    return TTBL_L3_BLOCK_SIZE;
}

/**
 * @brief 获取指定层级块映射大小的位移
 *
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级（框架编号，与硬件层级相反）
 * @return 该层级块大小的以 2 为底的对数；层级非法时按硬件 L3（4KiB）返回
 */
int arch_mmu_level_block_shift(int stage, int level)
{
    switch (level) {
        case 0:
            return TTBL_L3_BLOCK_SHIFT;

        case 1:
            return TTBL_L2_BLOCK_SHIFT;

        case 2:
            return TTBL_L1_BLOCK_SHIFT;

        case 3:
            return TTBL_L0_BLOCK_SHIFT;

        default:
            break;
    };

    return TTBL_L3_BLOCK_SHIFT;
}

/**
 * @brief 获取指定层级块映射的地址掩码
 *
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级（框架编号，与硬件层级相反）
 * @return 该层级块起始地址的对齐掩码；层级非法时按硬件 L3 掩码返回
 */
physical_addr_t arch_mmu_level_map_mask(int stage, int level)
{
    switch (level) {
        case 0:
            return TTBL_L3_MAP_MASK;

        case 1:
            return TTBL_L2_MAP_MASK;

        case 2:
            return TTBL_L1_MAP_MASK;

        case 3:
            return TTBL_L0_MAP_MASK;

        default:
            break;
    };

    return TTBL_L3_MAP_MASK;
}

/**
 * @brief 提取输入地址在指定层级的页表索引
 *
 * @param ia 输入地址（虚拟地址或客户机物理地址）
 * @param stage MMU 阶段（当前未使用，两个阶段索引计算相同）
 * @param level 页表层级（框架编号，与硬件层级相反）
 * @return 该层级对应的页表索引；层级非法时按硬件 L3 索引返回
 *
 * @details 硬件层级掩码：L3 为地址位 [20:12]，L2 为 [28:21]，
 *          L1 为 [38:30]，L0 为 [47:39]。
 */
int arch_mmu_level_index(physical_addr_t ia, int stage, int level)
{
    switch (level) {
        case 0:
            return (ia & TTBL_L3_INDEX_MASK) >> TTBL_L3_INDEX_SHIFT;

        case 1:
            return (ia & TTBL_L2_INDEX_MASK) >> TTBL_L2_INDEX_SHIFT;

        case 2:
            return (ia & TTBL_L1_INDEX_MASK) >> TTBL_L1_INDEX_SHIFT;

        case 3:
            return (ia & TTBL_L0_INDEX_MASK) >> TTBL_L0_INDEX_SHIFT;

        default:
            break;
    };

    return (ia & TTBL_L3_INDEX_MASK) >> TTBL_L3_INDEX_SHIFT;
}

/**
 * @brief 获取指定层级页表索引的位移
 *
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级（框架编号，与硬件层级相反）
 * @return 该层级页表索引的最低位位移（bit 数）；层级非法时按硬件 L3 返回
 */
int arch_mmu_level_index_shift(int stage, int level)
{
    switch (level) {
        case 0:
            return TTBL_L3_INDEX_SHIFT;

        case 1:
            return TTBL_L2_INDEX_SHIFT;

        case 2:
            return TTBL_L1_INDEX_SHIFT;

        case 3:
            return TTBL_L0_INDEX_SHIFT;

        default:
            break;
    };

    return TTBL_L3_INDEX_SHIFT;
}

/**
 * @brief 根据内存标志填充长描述符页表项属性
 *
 * @param flags 输出：待填充的页表项属性
 * @param stage MMU 阶段（MMU_STAGE2 为 Guest 阶段，其余为 Hypervisor 阶段）
 * @param mflags VMM 内存区域标志（VMM_REGION_* 用于第二阶段，VMM_MEMORY_* 用于第一阶段）
 *
 * @details 第二阶段：共享域固定为内层可共享（sh=3），虚拟区域置
 *          不可访问（HAP=0），只读区域映射为只读（HAP），其余可读写；
 *          缓存属性按 CACHEABLE/BUFFERABLE 选择 Device 强序（0x0）、
 *          Normal-NC、WT（0xA）或 WB（0xF）。
 *          第一阶段：AP 按可写/可读选择 EL1 权限，XN 由可执行标志取反，
 *          固定非安全（ns=1）且内层可共享；MAIR 索引（aindex）按
 *          缓存/缓冲/设备/DMA 一致性标志选择 Normal WB/WT/NC 或
 *          Device-nGnRE。既不可写也不可读的区域会同时清除访问标志 af。
 */
void arch_mmu_pgflags_set(arch_page_flags_t *flags, int stage, uint32_t mflags)
{
    if (stage == MMU_STAGE2) {
        flags->sh = 3U;

        if (mflags & VMM_REGION_VIRTUAL) {
            flags->af = 0;
            flags->ap = TTBL_HAP_NOACCESS;
        } else if (mflags & VMM_REGION_READONLY) {
            flags->af = 1;
            flags->ap = TTBL_HAP_READONLY;
        } else {
            flags->af = 1;
            flags->ap = TTBL_HAP_READWRITE;
        }

        /* memattr in stage 2
         * ------------------
         *  0x0 - strongly ordered
         *  0x5 - normal-memory NC
         *  0xA - normal-memory WT
         *  0xF - normal-memory WB
         */
        if (mflags & VMM_REGION_CACHEABLE) {
            if (mflags & VMM_REGION_BUFFERABLE) {
                flags->memattr = 0xF;
            } else {
                flags->memattr = 0xA;
            }
        } else {
            flags->memattr = 0x0;
        }
    } else {
        flags->af = 1;

        if (mflags & VMM_MEMORY_WRITEABLE) {
            flags->ap = TTBL_AP_SRW_U;
        } else if (mflags & VMM_MEMORY_READABLE) {
            flags->ap = TTBL_AP_SR_U;
        } else {
            flags->af = 0;
            flags->ap = TTBL_AP_SR_U;
        }

        flags->xn = (mflags & VMM_MEMORY_EXECUTABLE) ? 0 : 1;
        flags->ns = 1;
        flags->sh = TTBL_SH_INNER_SHAREABLE;

        if ((mflags & VMM_MEMORY_CACHEABLE) && (mflags & VMM_MEMORY_BUFFERABLE)) {
            flags->aindex = AINDEX_NORMAL_WB;
        } else if (mflags & VMM_MEMORY_CACHEABLE) {
            flags->aindex = AINDEX_NORMAL_WT;
        } else if (mflags & VMM_MEMORY_BUFFERABLE) {
            flags->aindex = AINDEX_NORMAL_WB;
        } else if (mflags & VMM_MEMORY_IO_DEVICE) {
            flags->aindex = AINDEX_DEVICE_nGnRE;
        } else if (mflags & VMM_MEMORY_DMA_COHERENT) {
            flags->aindex = AINDEX_NORMAL_WB;
        } else if (mflags & VMM_MEMORY_DMA_NONCOHERENT) {
            flags->aindex = AINDEX_NORMAL_NC;
        } else {
            flags->aindex = AINDEX_NORMAL_NC;
        }
    }
}

/**
 * @brief 页表项更新后的同步
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 *
 * @details 通过 cpu_mmu_sync_tte() 保证页表项写入对硬件遍历可见。
 */
void arch_mmu_pte_sync(arch_pte_t *pte, int stage, int level)
{
    cpu_mmu_sync_tte(pte);
}

/**
 * @brief 清除页表项
 *
 * @param pte 待清除的页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 */
void arch_mmu_pte_clear(arch_pte_t *pte, int stage, int level)
{
    *pte = 0x0;
}

/**
 * @brief 判断页表项是否有效
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（0 表示最后一级）
 * @return 有效返回 TRUE，否则返回 FALSE
 *
 * @details 最后一级须同时置位表位（bit1）与有效位（bit0）；
 *          非最后一级只需二者之一置位即视为有效。
 */
bool arch_mmu_pte_is_valid(arch_pte_t *pte, int stage, int level)
{
    if (!level) {
        /* For last level, check both valid bit and table bit */
        return ((*pte & TTBL_TABLE_MASK) && (*pte & TTBL_VALID_MASK)) ? TRUE : FALSE;
    }

    /* For non-last levels, check valid bit or table bit */
    return ((*pte & TTBL_TABLE_MASK) || (*pte & TTBL_VALID_MASK)) ? TRUE : FALSE;
}

/**
 * @brief 从页表项中提取输出的物理地址
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @return 输出地址字段（OUTADDR，掩码 TTBL_OUTADDR_MASK）对应的物理地址
 */
physical_addr_t arch_mmu_pte_addr(arch_pte_t *pte, int stage, int level)
{
    return *pte & TTBL_OUTADDR_MASK;
}

/**
 * @brief 从页表项中解析出页表项属性
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（MMU_STAGE2 解析 HAP/memattr 等 Guest 字段，
 *              其余解析 AP/NS/MAIR 索引等 Hypervisor 字段）
 * @param level 页表层级（当前未使用）
 * @param out_flags 输出：解析得到的页表项属性
 */
void arch_mmu_pte_flags(arch_pte_t *pte, int stage, int level, arch_page_flags_t *out_flags)
{
    if (stage == MMU_STAGE2) {
        out_flags->xn      = (*pte & TTBL_STAGE2_UPPER_XN_MASK) >> TTBL_STAGE2_UPPER_XN_SHIFT;
        out_flags->cont    = (*pte & TTBL_STAGE2_UPPER_CONT_MASK) >> TTBL_STAGE2_UPPER_CONT_SHIFT;
        out_flags->af      = (*pte & TTBL_STAGE2_LOWER_AF_MASK) >> TTBL_STAGE2_LOWER_AF_SHIFT;
        out_flags->sh      = (*pte & TTBL_STAGE2_LOWER_SH_MASK) >> TTBL_STAGE2_LOWER_SH_SHIFT;
        out_flags->ap      = (*pte & TTBL_STAGE2_LOWER_HAP_MASK) >> TTBL_STAGE2_LOWER_HAP_SHIFT;
        out_flags->memattr = (*pte & TTBL_STAGE2_LOWER_MEMATTR_MASK) >> TTBL_STAGE2_LOWER_MEMATTR_SHIFT;
    } else {
        out_flags->xn     = (*pte & TTBL_STAGE1_UPPER_XN_MASK) >> TTBL_STAGE1_UPPER_XN_SHIFT;
        out_flags->pxn    = (*pte & TTBL_STAGE1_UPPER_PXN_MASK) >> TTBL_STAGE1_UPPER_PXN_SHIFT;
        out_flags->cont   = (*pte & TTBL_STAGE1_UPPER_CONT_MASK) >> TTBL_STAGE1_UPPER_CONT_SHIFT;
        out_flags->ng     = (*pte & TTBL_STAGE1_LOWER_NG_MASK) >> TTBL_STAGE1_LOWER_NG_SHIFT;
        out_flags->af     = (*pte & TTBL_STAGE1_LOWER_AF_MASK) >> TTBL_STAGE1_LOWER_AF_SHIFT;
        out_flags->sh     = (*pte & TTBL_STAGE1_LOWER_SH_MASK) >> TTBL_STAGE1_LOWER_SH_SHIFT;
        out_flags->ap     = (*pte & TTBL_STAGE1_LOWER_AP_MASK) >> TTBL_STAGE1_LOWER_AP_SHIFT;
        out_flags->ns     = (*pte & TTBL_STAGE1_LOWER_NS_MASK) >> TTBL_STAGE1_LOWER_NS_SHIFT;
        out_flags->aindex = (*pte & TTBL_STAGE1_LOWER_AINDEX_MASK) >> TTBL_STAGE1_LOWER_AINDEX_SHIFT;
    }
}

/**
 * @brief 根据物理地址和属性构造块/页页表项
 *
 * @param pte 输出：页表项指针
 * @param stage MMU 阶段（MMU_STAGE2 写入 HAP/memattr 字段，其余写入
 *              AP/NS/MAIR 索引等字段）
 * @param level 页表层级（用于块地址对齐掩码；0 表示最后一级）
 * @param pa 映射到的物理地址
 * @param flags 页表项属性
 *
 * @details 物理地址先按该层级映射掩码对齐、再截取输出地址字段；
 *          最后一级额外置位 bit1（页描述符属性），并始终置位有效位。
 */
void arch_mmu_pte_set(arch_pte_t *pte, int stage, int level, physical_addr_t pa, arch_page_flags_t *flags)
{
    *pte = pa & arch_mmu_level_map_mask(stage, level);
    *pte = *pte & TTBL_OUTADDR_MASK;

    if (stage == MMU_STAGE2) {
        *pte |= ((uint64_t)flags->xn << TTBL_STAGE2_UPPER_XN_SHIFT) & TTBL_STAGE2_UPPER_XN_MASK;
        *pte |= ((uint64_t)flags->cont << TTBL_STAGE2_UPPER_CONT_SHIFT) & TTBL_STAGE2_UPPER_CONT_MASK;
        *pte |= ((uint64_t)flags->af << TTBL_STAGE2_LOWER_AF_SHIFT) & TTBL_STAGE1_LOWER_AF_MASK;
        *pte |= ((uint64_t)flags->sh << TTBL_STAGE2_LOWER_SH_SHIFT) & TTBL_STAGE2_LOWER_SH_MASK;
        *pte |= ((uint64_t)flags->ap << TTBL_STAGE2_LOWER_HAP_SHIFT) & TTBL_STAGE2_LOWER_HAP_MASK;
        *pte |= ((uint64_t)flags->memattr << TTBL_STAGE2_LOWER_MEMATTR_SHIFT) & TTBL_STAGE2_LOWER_MEMATTR_MASK;
    } else {
        *pte |= ((uint64_t)flags->xn << TTBL_STAGE1_UPPER_XN_SHIFT) & TTBL_STAGE1_UPPER_XN_MASK;
        *pte |= ((uint64_t)flags->pxn << TTBL_STAGE1_UPPER_PXN_SHIFT) & TTBL_STAGE1_UPPER_PXN_MASK;
        *pte |= ((uint64_t)flags->cont << TTBL_STAGE1_UPPER_CONT_SHIFT) & TTBL_STAGE1_UPPER_CONT_MASK;
        *pte |= ((uint64_t)flags->ng << TTBL_STAGE1_LOWER_NG_SHIFT) & TTBL_STAGE1_LOWER_NG_MASK;
        *pte |= ((uint64_t)flags->af << TTBL_STAGE1_LOWER_AF_SHIFT) & TTBL_STAGE1_LOWER_AF_MASK;
        *pte |= ((uint64_t)flags->sh << TTBL_STAGE1_LOWER_SH_SHIFT) & TTBL_STAGE1_LOWER_SH_MASK;
        *pte |= ((uint64_t)flags->ap << TTBL_STAGE1_LOWER_AP_SHIFT) & TTBL_STAGE1_LOWER_AP_MASK;
        *pte |= ((uint64_t)flags->ns << TTBL_STAGE1_LOWER_NS_SHIFT) & TTBL_STAGE1_LOWER_NS_MASK;
        *pte |= ((uint64_t)flags->aindex << TTBL_STAGE1_LOWER_AINDEX_SHIFT) & TTBL_STAGE1_LOWER_AINDEX_MASK;
    }

    if (!level) {
        *pte |= TTBL_TABLE_MASK;
    }

    *pte |= TTBL_VALID_MASK;
}

/**
 * @brief 判断页表项是否指向下一级页表
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（0 表示最后一级）
 * @return 非最后一级且表位（bit1）与有效位（bit0）同时置位时返回 TRUE；
 *         最后一级恒返回 FALSE
 */
bool arch_mmu_pte_is_table(arch_pte_t *pte, int stage, int level)
{
    if (!level) {
        /* For last level, always return false */
        return FALSE;
    }

    /* For non-last levels, check both valid bit and table bit */
    return ((*pte & TTBL_TABLE_MASK) && (*pte & TTBL_VALID_MASK)) ? TRUE : FALSE;
}

/**
 * @brief 从页表项中提取下一级页表的物理地址
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @return 下一级页表的物理地址（输出地址字段）
 */
physical_addr_t arch_mmu_pte_table_addr(arch_pte_t *pte, int stage, int level)
{
    return *pte & TTBL_OUTADDR_MASK;
}

/**
 * @brief 构造指向下一级页表的表描述符页表项
 *
 * @param pte 输出：页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @param table_pa 下一级页表的物理地址
 *
 * @details 截取输出地址字段后同时置位表位（bit1）与有效位（bit0）。
 */
void arch_mmu_pte_set_table(arch_pte_t *pte, int stage, int level, physical_addr_t table_pa)
{
    *pte = table_pa & TTBL_OUTADDR_MASK;
    *pte |= (TTBL_TABLE_MASK | TTBL_VALID_MASK);
}

/**
 * @brief 测试嵌套页表（第二阶段 + 第一阶段）下的地址转换结果
 *
 * @param s2_table_pa 第二阶段页表根表物理地址
 * @param s1_avail 是否存在第一阶段页表
 * @param s1_table_pa 第一阶段页表根表物理地址
 * @param flags 测试标志（MMU_TEST_WRITE 表示写访问测试）
 * @param addr 待测试的虚拟地址
 * @param out_addr 输出：转换得到的物理地址；故障时输出故障地址
 * @param out_fault_flags 输出：故障标志（MMU_TEST_FAULT_S1/NOMAP/UNKNOWN/READ/WRITE）
 * @return 成功返回 0；查找页表或页失败返回 VMM_ERR_FAIL
 *
 * @details 关中断状态下通过 cpu_mmu_at_test_exec() 执行硬件地址转换
 *          测试（AT 指令）；若硬件转换失败，则依据故障来源（第一阶段
 *          或第二阶段）用软件页表 mmu_page_table_find()/mmu_get_page()
 *          补查映射：无映射故障逐级将客户机虚拟地址翻译为客户机物理
 *          地址再翻译为宿主物理地址；读/写权限故障且来自第一阶段时
 *          仅翻译到客户机物理地址。转换成功时直接输出硬件结果。
 */
int arch_mmu_test_nested_page_table(
    physical_addr_t s2_table_pa, bool s1_avail, physical_addr_t s1_table_pa, uint32_t flags, virtual_addr_t addr, physical_addr_t *out_addr,
    uint32_t *out_fault_flags)
{
    irq_flags_t                   f;
    struct mmu_page               pg;
    struct mmu_page_table        *s1_page_table, *s2_page_table;
    struct cpu_mmu_at_test_result t = {0};

    arch_cpu_irq_save(f);
    cpu_mmu_at_test_exec(s2_table_pa, s1_avail, s1_table_pa, addr, (flags & MMU_TEST_WRITE) ? TRUE : FALSE, &t);
    arch_cpu_irq_restore(f);

    *out_addr        = 0;
    *out_fault_flags = 0;

    if (t.fault) {
        *out_fault_flags |= (t.fault_s2) ? 0 : MMU_TEST_FAULT_S1;

        if (t.fault_translation) {
            *out_fault_flags |= MMU_TEST_FAULT_NOMAP;
        } else if (t.fault_unknown) {
            *out_fault_flags |= MMU_TEST_FAULT_UNKNOWN;
        }

        *out_fault_flags |= (flags & MMU_TEST_WRITE) ? MMU_TEST_FAULT_WRITE : MMU_TEST_FAULT_READ;

        *out_addr = addr;

        if (*out_fault_flags & MMU_TEST_FAULT_NOMAP) {
            if (s1_avail) {
                s1_page_table = mmu_page_table_find(MMU_STAGE1, s1_table_pa);

                if (!s1_page_table) {
                    return VMM_ERR_FAIL;
                }

                if (!mmu_get_page(s1_page_table, *out_addr, &pg)) {
                    *out_addr = pg.oa | (addr & (pg.size - 1));
                }
            }

            s2_page_table = mmu_page_table_find(MMU_STAGE2, s2_table_pa);

            if (!s2_page_table) {
                return VMM_ERR_FAIL;
            }

            if (!mmu_get_page(s2_page_table, *out_addr, &pg)) {
                *out_addr = pg.oa | (*out_addr & (pg.size - 1));
            }
        } else if (*out_fault_flags & (MMU_TEST_FAULT_READ | MMU_TEST_FAULT_WRITE)) {
            if (*out_fault_flags & MMU_TEST_FAULT_S1) {
                *out_addr = addr;
            } else if (s1_avail) {
                s1_page_table = mmu_page_table_find(MMU_STAGE1, s1_table_pa);

                if (!s1_page_table) {
                    return VMM_ERR_FAIL;
                }

                if (!mmu_get_page(s1_page_table, *out_addr, &pg)) {
                    *out_addr = pg.oa | (addr & (pg.size - 1));
                }
            }
        }
    } else {
        *out_addr = t.addr;
    }

    return 0;
}

/**
 * @brief 获取当前第二阶段页表的物理地址
 *
 * @return 当前 TTBR（Hypervisor 配置的 Guest 根表）物理地址
 */
physical_addr_t arch_mmu_stage2_current_page_table_addr(void)
{
    return cpu_stage2_ttable_pa();
}

/**
 * @brief 获取当前第二阶段使用的 VMID
 *
 * @return 当前虚拟机标识（VMID）
 */
uint32_t arch_mmu_stage2_current_vmid(void)
{
    return cpu_stage2_vmid();
}

/**
 * @brief 切换第二阶段页表
 *
 * @param have_vmid 是否携带 VMID（当前未使用，vmid 始终传入）
 * @param vmid 虚拟机标识（VMID）
 * @param table_phys 新页表根表的物理地址
 * @return 固定返回 VMM_OK
 *
 * @details 通过 cpu_stage2_update() 装载新的根表地址与 VMID。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int arch_mmu_stage2_change_page_table(bool have_vmid, uint32_t vmid, physical_addr_t table_phys)
{
    cpu_stage2_update(table_phys, vmid);

    return VMM_OK;
}
