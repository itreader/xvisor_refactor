/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file cpu_mmu.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V CPU 架构相关 MMU 操作的实现
 *
 * @details 实现通用 MMU 框架所需的架构相关回调，包括页表对齐与大小计算、
 *          页表层级索引计算、页表项（PTE）编解码、第一阶段/第二阶段
 *          （G 阶段）地址转换属性设置、TLB 刷新，以及基于 HLV/HSV 指令
 *          的嵌套页表映射测试。
 */

#include <arch_barrier.h>
#include <arch_cpu_irq.h>
#include <generic_mmu.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_host_address_space.h>
#include <vmm_smp.h>
#include <vmm_types.h>

#include <cpu_hwcap.h>
#include <cpu_sbi.h>
#include <cpu_tlb.h>
#include <cpu_vcpu_trap.h>
#include <cpu_vcpu_unpriv.h>

#ifdef CONFIG_64BIT
/* 默认假定为 Sv39 模式 */
uint64_t riscv_stage1_mode = SATP_MODE_SV39;
#else
/* 默认假定为 Sv32 模式 */
uint64_t riscv_stage1_mode = SATP_MODE_SV32;
#endif

/**
 * @brief 获取页表的最小对齐阶数
 *
 * @param stage MMU 阶段（当前未使用，所有阶段均按页对齐）
 * @return 页表最小对齐阶数（以 2 为底字节数的对数）
 */
int arch_mmu_page_table_min_align_order(int stage)
{
    return PAGE_TABLE_PAGE_SIZE_SHIFT;
}

/**
 * @brief 获取指定阶段、指定层级页表的对齐阶数
 *
 * @param stage MMU 阶段
 * @param level 页表层级
 * @return 页表对齐阶数；第二阶段根页表按 4 倍页大小（16 KiB）对齐
 */
int arch_mmu_page_table_align_order(int stage, int level)
{
    if (stage != MMU_STAGE1 && level == arch_mmu_start_level(stage)) {
        return PAGE_TABLE_PAGE_SIZE_SHIFT + 2;
    }

    return PAGE_TABLE_PAGE_SIZE_SHIFT;
}

/**
 * @brief 获取指定阶段、指定层级页表的大小阶数
 *
 * @param stage MMU 阶段
 * @param level 页表层级
 * @return 页表大小阶数；第二阶段根页表为 4 倍页大小（16 KiB）
 */
int arch_mmu_page_table_size_order(int stage, int level)
{
    if (stage != MMU_STAGE1 && level == arch_mmu_start_level(stage)) {
        return PAGE_TABLE_PAGE_SIZE_SHIFT + 2;
    }

    return PAGE_TABLE_PAGE_SIZE_SHIFT;
}

/**
 * @brief 刷新第二阶段（G 阶段）的 TLB 表项
 *
 * @param remote 是否通过 SBI 在远端 HART 上执行刷新
 * @param use_vmid 是否按 VMID 过滤
 * @param vmid 虚拟机标识（VMID）
 * @param gpa 客户机物理地址起始
 * @param gsz 需要刷新的地址范围大小
 */
void arch_mmu_stage2_tlbflush(bool remote, bool use_vmid, uint32_t vmid, physical_addr_t gpa, physical_size_t gsz)
{
    physical_addr_t off;

    if (remote) {
        if (use_vmid) {
            sbi_remote_hfence_gvma_vmid(NULL, gpa, gsz, vmid);
        } else {
            sbi_remote_hfence_gvma(NULL, gpa, gsz);
        }
    } else {
        if (use_vmid) {
            for (off = 0; off < gsz; off += VMM_PAGE_SIZE) {
                __hfence_gvma_vmid_gpa((gpa + off) >> 2, vmid);
            }
        } else {
            for (off = 0; off < gsz; off += VMM_PAGE_SIZE) {
                __hfence_gvma_gpa((gpa + off) >> 2);
            }
        }
    }
}

/**
 * @brief 刷新第一阶段（VS 阶段）的 TLB 表项
 *
 * @param remote 是否通过 SBI 在远端 HART 上执行刷新
 * @param use_asid 是否按 ASID 过滤
 * @param asid 地址空间标识（ASID）
 * @param va 虚拟地址起始
 * @param size 需要刷新的地址范围大小
 */
void arch_mmu_stage1_tlbflush(bool remote, bool use_asid, uint32_t asid, virtual_addr_t va, virtual_size_t size)
{
    virtual_addr_t off;

    if (remote) {
        if (use_asid) {
            sbi_remote_sfence_vma_asid(NULL, va, size, asid);
        } else {
            sbi_remote_sfence_vma(NULL, va, size);
        }
    } else {
        if (use_asid) {
            for (off = 0; off < size; off += VMM_PAGE_SIZE) {
                __sfence_vma_asid_va(asid, va + off);
            }
        } else {
            for (off = 0; off < size; off += VMM_PAGE_SIZE) {
                __sfence_vma_va(va + off);
            }
        }
    }
}

/**
 * @brief 判断给定大小是否为合法的块映射大小
 *
 * @param size 待检查的映射大小
 * @return 是合法块大小时返回 TRUE，否则返回 FALSE
 */
bool arch_mmu_valid_block_size(physical_size_t size)
{
    if (
#ifdef CONFIG_64BIT
        (size == PAGE_TABLE_L4_BLOCK_SIZE) || (size == PAGE_TABLE_L3_BLOCK_SIZE) || (size == PAGE_TABLE_L2_BLOCK_SIZE) ||
#endif
        (size == PAGE_TABLE_L1_BLOCK_SIZE) || (size == PAGE_TABLE_L0_BLOCK_SIZE)) {
        return TRUE;
    }

    return FALSE;
}

/**
 * @brief 获取指定阶段页表的起始（最高）层级
 *
 * @param stage MMU 阶段
 * @return 起始层级；模式未知时返回 0
 *
 * @details 第一阶段依据 satp 的 MODE 字段，第二阶段依据 hgatp 的 MODE 字段，
 *          分别返回 Sv32/Sv39/Sv48/Sv57（或对应的 x4 模式）的根页表层级。
 */
int arch_mmu_start_level(int stage)
{
    if (stage == MMU_STAGE1) {
        switch (riscv_stage1_mode) {
            case SATP_MODE_SV32:
                return 1;
#ifdef CONFIG_64BIT

            case SATP_MODE_SV39:
                return 2;

            case SATP_MODE_SV48:
                return 3;

            case SATP_MODE_SV57:
                return 4;
#endif

            default:
                return 0;
        };
    } else {
        switch (riscv_stage2_mode) {
            case HGATP_MODE_SV32X4:
                return 1;
#ifdef CONFIG_64BIT

            case HGATP_MODE_SV39X4:
                return 2;

            case HGATP_MODE_SV48X4:
                return 3;

            case HGATP_MODE_SV57X4:
                return 4;
#endif

            default:
                return 0;
        };
    }
}

/**
 * @brief 获取指定层级块映射的大小
 *
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级
 * @return 该层级块的大小（字节）；层级非法时按 L0 块大小返回
 */
physical_size_t arch_mmu_level_block_size(int stage, int level)
{
    switch (level) {
        case 0:
            return PAGE_TABLE_L0_BLOCK_SIZE;

        case 1:
            return PAGE_TABLE_L1_BLOCK_SIZE;
#ifdef CONFIG_64BIT

        case 2:
            return PAGE_TABLE_L2_BLOCK_SIZE;

        case 3:
            return PAGE_TABLE_L3_BLOCK_SIZE;

        case 4:
            return PAGE_TABLE_L4_BLOCK_SIZE;
#endif

        default:
            break;
    };

    return PAGE_TABLE_L0_BLOCK_SIZE;
}

/**
 * @brief 获取指定层级块映射大小的位移
 *
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级
 * @return 该层级块大小的位移（以 2 为底字节数的对数）；层级非法时按 L0 返回
 */
int arch_mmu_level_block_shift(int stage, int level)
{
    switch (level) {
        case 0:
            return PAGE_TABLE_L0_BLOCK_SHIFT;

        case 1:
            return PAGE_TABLE_L1_BLOCK_SHIFT;
#ifdef CONFIG_64BIT

        case 2:
            return PAGE_TABLE_L2_BLOCK_SHIFT;

        case 3:
            return PAGE_TABLE_L3_BLOCK_SHIFT;

        case 4:
            return PAGE_TABLE_L4_BLOCK_SHIFT;
#endif

        default:
            break;
    };

    return PAGE_TABLE_L0_BLOCK_SHIFT;
}

/**
 * @brief 获取指定层级块映射的地址掩码
 *
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级
 * @return 该层级块起始地址的对齐掩码；层级非法时按 L0 返回
 */
physical_addr_t arch_mmu_level_map_mask(int stage, int level)
{
    switch (level) {
        case 0:
            return PAGE_TABLE_L0_MAP_MASK;

        case 1:
            return PAGE_TABLE_L1_MAP_MASK;
#ifdef CONFIG_64BIT

        case 2:
            return PAGE_TABLE_L2_MAP_MASK;

        case 3:
            return PAGE_TABLE_L3_MAP_MASK;

        case 4:
            return PAGE_TABLE_L4_MAP_MASK;
#endif

        default:
            break;
    };

    return PAGE_TABLE_L0_MAP_MASK;
}

/**
 * @brief 提取输入地址在指定层级的页表索引
 *
 * @param ia 待转换的虚拟地址或客户机物理地址
 * @param stage MMU 阶段
 * @param level 页表层级
 * @return 该层级对应的页表索引
 *
 * @details 第二阶段根页表为 4 倍页大小（Sv32x4/Sv39x4 等），其根索引
 *          比第一阶段宽 2 位，因此需要扩展索引掩码。
 */
int arch_mmu_level_index(physical_addr_t ia, int stage, int level)
{
    int             shift = PAGE_TABLE_L0_INDEX_SHIFT;
    physical_addr_t mask  = PAGE_TABLE_L0_INDEX_MASK;

    switch (level) {
        case 0:
            mask  = PAGE_TABLE_L0_INDEX_MASK;
            shift = PAGE_TABLE_L0_INDEX_SHIFT;
            break;

        case 1:
            mask  = PAGE_TABLE_L1_INDEX_MASK;
            shift = PAGE_TABLE_L1_INDEX_SHIFT;
            break;
#ifdef CONFIG_64BIT

        case 2:
            mask  = PAGE_TABLE_L2_INDEX_MASK;
            shift = PAGE_TABLE_L2_INDEX_SHIFT;
            break;

        case 3:
            mask  = PAGE_TABLE_L3_INDEX_MASK;
            shift = PAGE_TABLE_L3_INDEX_SHIFT;
            break;

        case 4:
            mask  = PAGE_TABLE_L4_INDEX_MASK;
            shift = PAGE_TABLE_L4_INDEX_SHIFT;
            break;
#endif

        default:
            break;
    };

    if (stage != MMU_STAGE1 && level == arch_mmu_start_level(stage)) {
        mask = (mask << 2) | (0x3ULL << shift);
    }

    return (ia & mask) >> shift;
}

/**
 * @brief 获取指定层级页表索引的位移
 *
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级
 * @return 该层级页表索引的位移（bit 数）；层级非法时按 L0 返回
 */
int arch_mmu_level_index_shift(int stage, int level)
{
    switch (level) {
        case 0:
            return PAGE_TABLE_L0_INDEX_SHIFT;

        case 1:
            return PAGE_TABLE_L1_INDEX_SHIFT;
#ifdef CONFIG_64BIT

        case 2:
            return PAGE_TABLE_L2_INDEX_SHIFT;

        case 3:
            return PAGE_TABLE_L3_INDEX_SHIFT;

        case 4:
            return PAGE_TABLE_L4_INDEX_SHIFT;
#endif

        default:
            break;
    };

    return PAGE_TABLE_L0_INDEX_SHIFT;
}

/**
 * @brief 根据内存区域标志填充页表项属性
 *
 * @param flags 输出：待填充的页表项属性
 * @param stage MMU 阶段
 * @param mflags VMM 内存区域标志（VMM_REGION_* 与 VMM_MEMORY_*）
 *
 * @details 第二阶段页表项固定置位 A/D、U=1，且只读区域同时保留可执行权限；
 *          第一阶段页表项固定置位 A/D、G=1，R/W/X 由内存标志决定。
 */
void arch_mmu_pgflags_set(arch_page_flags_t *flags, int stage, uint32_t mflags)
{
    if (stage == MMU_STAGE2) {
        flags->rsw      = 0;
        flags->accessed = 1;
        flags->dirty    = 1;
        flags->global   = 0;
        flags->user     = 1;

        if (mflags & VMM_REGION_VIRTUAL) {
            flags->read    = 0;
            flags->write   = 0;
            flags->execute = 1;
        } else if (mflags & VMM_REGION_READONLY) {
            flags->read    = 1;
            flags->write   = 0;
            flags->execute = 1;
        } else {
            flags->read    = 1;
            flags->write   = 1;
            flags->execute = 1;
        }

        flags->valid = 1;
    } else {
        flags->rsw      = 0;
        flags->accessed = 1;
        flags->dirty    = 1;
        flags->global   = 1;
        flags->user     = 0;
        flags->execute  = (mflags & VMM_MEMORY_EXECUTABLE) ? 1 : 0;
        flags->write    = (mflags & VMM_MEMORY_WRITEABLE) ? 1 : 0;
        flags->read     = (mflags & VMM_MEMORY_READABLE) ? 1 : 0;
        flags->valid    = 1;

        /*
         * 以下内存标志当前被忽略：
         * VMM_MEMORY_CACHEABLE
         * VMM_MEMORY_BUFFERABLE
         * VMM_MEMORY_IO_DEVICE
         * VMM_MEMORY_DMA_COHERENT
         * VMM_MEMORY_DMA_NONCOHERENT
         */
    }
}

/**
 * @brief 页表项更新后的同步屏障
 *
 * @param pte 页表项指针（当前未使用）
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 *
 * @details 通过 SMP 内存屏障保证页表项写入对其他 HART 可见。
 */
void arch_mmu_pte_sync(arch_pte_t *pte, int stage, int level)
{
    arch_smp_mb();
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
 * @param level 页表层级（当前未使用）
 * @return 页表项有效（V 位为 1）返回 TRUE，否则返回 FALSE
 */
bool arch_mmu_pte_is_valid(arch_pte_t *pte, int stage, int level)
{
    return (*pte & PAGE_TABLE_PTE_VALID_MASK) ? TRUE : FALSE;
}

/**
 * @brief 从页表项中提取物理地址
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @return 页表项指向的物理地址
 */
physical_addr_t arch_mmu_pte_addr(arch_pte_t *pte, int stage, int level)
{
    return ((*pte & PAGE_TABLE_PTE_ADDR_MASK) >> PAGE_TABLE_PTE_ADDR_SHIFT) << PAGE_TABLE_PAGE_SIZE_SHIFT;
}

/**
 * @brief 从页表项中解析出页表项属性
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @param out_flags 输出：解析得到的页表项属性
 */
void arch_mmu_pte_flags(arch_pte_t *pte, int stage, int level, arch_page_flags_t *out_flags)
{
    out_flags->rsw      = (*pte & PAGE_TABLE_PTE_RSW_MASK) >> PAGE_TABLE_PTE_RSW_SHIFT;
    out_flags->dirty    = (*pte & PAGE_TABLE_PTE_DIRTY_MASK) >> PAGE_TABLE_PTE_DIRTY_SHIFT;
    out_flags->accessed = (*pte & PAGE_TABLE_PTE_ACCESSED_MASK) >> PAGE_TABLE_PTE_ACCESSED_SHIFT;
    out_flags->global   = (*pte & PAGE_TABLE_PTE_GLOBAL_MASK) >> PAGE_TABLE_PTE_GLOBAL_SHIFT;
    out_flags->user     = (*pte & PAGE_TABLE_PTE_USER_MASK) >> PAGE_TABLE_PTE_USER_SHIFT;
    out_flags->execute  = (*pte & PAGE_TABLE_PTE_EXECUTE_MASK) >> PAGE_TABLE_PTE_EXECUTE_SHIFT;
    out_flags->write    = (*pte & PAGE_TABLE_PTE_WRITE_MASK) >> PAGE_TABLE_PTE_WRITE_SHIFT;
    out_flags->read     = (*pte & PAGE_TABLE_PTE_READ_MASK) >> PAGE_TABLE_PTE_READ_SHIFT;
    out_flags->valid    = (*pte & PAGE_TABLE_PTE_VALID_MASK) >> PAGE_TABLE_PTE_VALID_SHIFT;
}

/**
 * @brief 根据物理地址和属性构造叶子页表项
 *
 * @param pte 输出：页表项指针
 * @param stage MMU 阶段
 * @param level 页表层级
 * @param pa 映射到的物理地址
 * @param flags 页表项属性
 *
 * @details 物理地址先按该层级的块大小对齐，再按 PTE 地址字段格式写入。
 */
void arch_mmu_pte_set(arch_pte_t *pte, int stage, int level, physical_addr_t pa, arch_page_flags_t *flags)
{
    *pte = pa & arch_mmu_level_map_mask(stage, level);
    *pte = *pte >> PAGE_TABLE_PAGE_SIZE_SHIFT;
    *pte = *pte << PAGE_TABLE_PTE_ADDR_SHIFT;
    *pte |= ((arch_pte_t)flags->rsw << PAGE_TABLE_PTE_RSW_SHIFT) & PAGE_TABLE_PTE_RSW_MASK;
    *pte |= ((arch_pte_t)flags->dirty << PAGE_TABLE_PTE_DIRTY_SHIFT) & PAGE_TABLE_PTE_DIRTY_MASK;
    *pte |= ((arch_pte_t)flags->accessed << PAGE_TABLE_PTE_ACCESSED_SHIFT) & PAGE_TABLE_PTE_ACCESSED_MASK;
    *pte |= ((arch_pte_t)flags->global << PAGE_TABLE_PTE_GLOBAL_SHIFT) & PAGE_TABLE_PTE_GLOBAL_MASK;
    *pte |= ((arch_pte_t)flags->user << PAGE_TABLE_PTE_USER_SHIFT) & PAGE_TABLE_PTE_USER_MASK;
    *pte |= ((arch_pte_t)flags->execute << PAGE_TABLE_PTE_EXECUTE_SHIFT) & PAGE_TABLE_PTE_EXECUTE_MASK;
    *pte |= ((arch_pte_t)flags->write << PAGE_TABLE_PTE_WRITE_SHIFT) & PAGE_TABLE_PTE_WRITE_MASK;
    *pte |= ((arch_pte_t)flags->read << PAGE_TABLE_PTE_READ_SHIFT) & PAGE_TABLE_PTE_READ_MASK;
    *pte |= PAGE_TABLE_PTE_VALID_MASK;
}

/**
 * @brief 判断页表项是否指向下一级页表
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @return 页表项未设置 R/W/X 权限位（即指向下一级页表）返回 TRUE，
 *         否则返回 FALSE
 */
bool arch_mmu_pte_is_table(arch_pte_t *pte, int stage, int level)
{
    return (*pte & PAGE_TABLE_PTE_PERM_MASK) ? FALSE : TRUE;
}

/**
 * @brief 从页表项中提取下一级页表的物理地址
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @return 下一级页表的物理地址
 */
physical_addr_t arch_mmu_pte_table_addr(arch_pte_t *pte, int stage, int level)
{
    return ((*pte & PAGE_TABLE_PTE_ADDR_MASK) >> PAGE_TABLE_PTE_ADDR_SHIFT) << PAGE_TABLE_PAGE_SIZE_SHIFT;
}

/**
 * @brief 构造指向下一级页表的页表项
 *
 * @param pte 输出：页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @param table_pa 下一级页表的物理地址
 */
void arch_mmu_pte_set_table(arch_pte_t *pte, int stage, int level, physical_addr_t table_pa)
{
    *pte = table_pa >> PAGE_TABLE_PAGE_SIZE_SHIFT;
    *pte = *pte << PAGE_TABLE_PTE_ADDR_SHIFT;
    *pte |= PAGE_TABLE_PTE_VALID_MASK;
}

/**
 * @brief 测试嵌套页表（第一阶段 + 第二阶段）下的地址转换结果
 *
 * @param s2_table_pa 第二阶段页表物理地址
 * @param s1_avail 是否存在第一阶段页表
 * @param s1_table_pa 第一阶段页表物理地址
 * @param flags 测试标志（MMU_TEST_WIDTH_* 与 MMU_TEST_WRITE）
 * @param addr 待测试的虚拟地址
 * @param out_addr 输出：转换后的物理地址，或触发异常时的故障地址
 * @param out_fault_flags 输出：异常类型标志（MMU_TEST_FAULT_*）
 * @return 成功返回 VMM_OK；测试宽度非法返回 VMM_ERR_INVALID；
 *         页表查找失败或异常信息不完整返回 VMM_ERR_FAIL
 *
 * @details 临时装载 vsatp/hgatp/stvec，在虚拟机上下文之外执行 HLV/HSV
 *          指令触发硬件嵌套转换，再根据 trap 信息判断故障来自第一阶段
 *          还是第二阶段，并查询对应页表确认是否存在映射。
 */
int arch_mmu_test_nested_page_table(
    physical_addr_t s2_table_pa, bool s1_avail, physical_addr_t s1_table_pa, uint32_t flags, virtual_addr_t addr, physical_addr_t *out_addr,
    uint32_t *out_fault_flags)
{
    int                    rc = VMM_OK;
    irq_flags_t            f;
    struct mmu_page        pg;
    struct mmu_page_table *s1_page_table;
    struct mmu_page_table *s2_page_table;
    struct cpu_vcpu_trap   trap      = {0};
    struct cpu_vcpu_trap  *trap_info = &trap;
    physical_addr_t        trap_gpa;
    uint64_t               tmp = -1UL;
    uint64_t               trap_gva;
    uint64_t               hstatus;
    uint64_t               stvec;
    uint64_t               vsatp;
    uint64_t               hgatp;

    hgatp = riscv_stage2_mode << HGATP_MODE_SHIFT;
    hgatp |= (s2_table_pa >> PAGE_TABLE_PAGE_SIZE_SHIFT) & HGATP_PPN;

    if (s1_avail) {
        vsatp = riscv_stage1_mode << SATP_MODE_SHIFT;
        vsatp |= (s1_table_pa >> PAGE_TABLE_PAGE_SIZE_SHIFT) & SATP_PPN;
    } else {
        vsatp = 0;
    }

    stvec = (uint64_t)&__cpu_vcpu_unpriv_trap_handler;

    arch_cpu_irq_save(f);

    hstatus = csr_read(CSR_HSTATUS);
    csr_set(CSR_HSTATUS, HSTATUS_SPVP);
    csr_clear(CSR_HSTATUS, HSTATUS_GVA);

    stvec = csr_swap(CSR_STVEC, stvec);
    vsatp = csr_swap(CSR_VSATP, vsatp);
    hgatp = csr_swap(CSR_HGATP, hgatp);

    if ((flags & MMU_TEST_WRITE) != 0) {
        /*
         * 临时寄存器 t0、t1、t2 分别对应寄存器号 5、6、7
         */
        if ((flags & MMU_TEST_WIDTH_8BIT) != 0) {
            asm volatile("\n"
                         ".option push\n"
                         ".option norvc\n"
                         "add t0, %[tmp], zero\n"
                         "add t1, %[trap_info], zero\n"
                         "add t2, %[addr], zero\n"
                         "hsv.b t0, (t2)\n"
                         ".option pop"
                         : [trap_info] "+&r"(trap_info)
                         : [tmp] "r"(tmp), [addr] "r"(addr)
                         : "t0", "t1", "t2", "memory");
        } else if ((flags & MMU_TEST_WIDTH_16BIT) != 0) {
            asm volatile("\n"
                         ".option push\n"
                         ".option norvc\n"
                         "add t0, %[tmp], zero\n"
                         "add t1, %[trap_info], zero\n"
                         "add t2, %[addr], zero\n"
                         "hsv.h t0, (t2)\n"
                         ".option pop"
                         : [trap_info] "+&r"(trap_info)
                         : [tmp] "r"(tmp), [addr] "r"(addr)
                         : "t0", "t1", "t2", "memory");
        } else if ((flags & MMU_TEST_WIDTH_32BIT) != 0) {
            asm volatile("\n"
                         ".option push\n"
                         ".option norvc\n"
                         "add t0, %[tmp], zero\n"
                         "add t1, %[trap_info], zero\n"
                         "add t2, %[addr], zero\n"
                         "hsv.w t0, (t2)\n"
                         ".option pop"
                         : [trap_info] "+&r"(trap_info)
                         : [tmp] "r"(tmp), [addr] "r"(addr)
                         : "t0", "t1", "t2", "memory");
        } else {
            rc = VMM_ERR_INVALID;
        }
    } else {
        if ((flags & MMU_TEST_WIDTH_8BIT) != 0) {
            asm volatile("\n"
                         ".option push\n"
                         ".option norvc\n"
                         "add t1, %[trap_info], zero\n"
                         "add t2, %[addr], zero\n"
                         "hlv.bu t0, (t2)\n"
                         "add %[tmp], t0, zero\n"
                         ".option pop"
                         : [trap_info] "+&r"(trap_info), [tmp] "=&r"(tmp)
                         : [addr] "r"(addr)
                         : "t0", "t1", "t2", "memory");
        } else if ((flags & MMU_TEST_WIDTH_16BIT) != 0) {
            asm volatile("\n"
                         ".option push\n"
                         ".option norvc\n"
                         "add t1, %[trap_info], zero\n"
                         "add t2, %[addr], zero\n"
                         "hlv.hu t0, (t2)\n"
                         "add %[tmp], t0, zero\n"
                         ".option pop"
                         : [trap_info] "+&r"(trap_info), [tmp] "=&r"(tmp)
                         : [addr] "r"(addr)
                         : "t0", "t1", "t2", "memory");
        } else if ((flags & MMU_TEST_WIDTH_32BIT) != 0) {
            asm volatile("\n"
                         ".option push\n"
                         ".option norvc\n"
                         "add t1, %[trap_info], zero\n"
                         "add t2, %[addr], zero\n"
#ifdef CONFIG_64BIT
                         "hlv.wu t0, (t2)\n"
#else
                         "hlv.w t0, (t2)\n"
#endif
                         "add %[tmp], t0, zero\n"
                         ".option pop"
                         : [trap_info] "+&r"(trap_info), [tmp] "=&r"(tmp)
                         : [addr] "r"(addr)
                         : "t0", "t1", "t2", "memory");
        } else {
            rc = VMM_ERR_INVALID;
        }
    }

    csr_write(CSR_HGATP, hgatp);
    csr_write(CSR_VSATP, vsatp);
    csr_write(CSR_STVEC, stvec);
    hstatus = csr_swap(CSR_HSTATUS, hstatus);

    arch_cpu_irq_restore(f);

    /*
     * 执行 HSV/HLV 指令会污染 TLB，因此需要通过
     * 使全部客户机与宿主的 TLB 表项失效来完成清理。
     */
    __hfence_gvma_all();
    __hfence_vvma_all();

    if (rc != 0) {
        return rc;
    }

    *out_fault_flags = 0;
    *out_addr        = 0;

    if (trap.scause != 0) {
        switch (trap.scause) {
            case CAUSE_LOAD_PAGE_FAULT:
                *out_fault_flags |= MMU_TEST_FAULT_S1;
                *out_fault_flags |= MMU_TEST_FAULT_READ;
                break;

            case CAUSE_STORE_PAGE_FAULT:
                *out_fault_flags |= MMU_TEST_FAULT_S1;
                *out_fault_flags |= MMU_TEST_FAULT_WRITE;
                break;

            case CAUSE_LOAD_GUEST_PAGE_FAULT:
                *out_fault_flags |= MMU_TEST_FAULT_READ;
                break;

            case CAUSE_STORE_GUEST_PAGE_FAULT:
                *out_fault_flags |= MMU_TEST_FAULT_WRITE;
                break;

            default:
                *out_fault_flags |= MMU_TEST_FAULT_UNKNOWN;
                break;
        };

        if (!(*out_fault_flags & MMU_TEST_FAULT_UNKNOWN)) {
            if (!(hstatus & HSTATUS_GVA)) {
                return VMM_ERR_FAIL;
            }
        }

        trap_gva = trap.stval;
        trap_gpa = ((physical_addr_t)trap.htval << 2);
        trap_gpa |= ((physical_addr_t)trap.stval & 0x3);

        if ((*out_fault_flags & MMU_TEST_FAULT_S1) != 0) {
            if (!s1_avail) {
                return VMM_ERR_FAIL;
            }

            s1_page_table = mmu_page_table_find(MMU_STAGE1, s1_table_pa);

            if (!s1_page_table) {
                return VMM_ERR_FAIL;
            }

            if (mmu_get_page(s1_page_table, trap_gva, &pg) != 0) {
                *out_fault_flags |= MMU_TEST_FAULT_NOMAP;
            }

            *out_addr = trap_gva;
        } else {
            s2_page_table = mmu_page_table_find(MMU_STAGE2, s2_table_pa);

            if (!s2_page_table) {
                return VMM_ERR_FAIL;
            }

            if (mmu_get_page(s2_page_table, trap_gpa, &pg) != 0) {
                *out_fault_flags |= MMU_TEST_FAULT_NOMAP;
            }

            *out_addr = trap_gpa;
        }
    } else {
        if (s1_avail) {
            s1_page_table = mmu_page_table_find(MMU_STAGE1, s1_table_pa);

            if (!s1_page_table) {
                return VMM_ERR_FAIL;
            }

            rc = mmu_get_page(s1_page_table, addr, &pg);

            if (rc != 0) {
                return rc;
            }

            *out_addr = pg.oa | (addr & (pg.size - 1));
        } else {
            *out_addr = addr;
        }

        s2_page_table = mmu_page_table_find(MMU_STAGE2, s2_table_pa);

        if (!s2_page_table) {
            return VMM_ERR_FAIL;
        }

        rc = mmu_get_page(s2_page_table, *out_addr, &pg);

        if (rc != 0) {
            return rc;
        }

        *out_addr = pg.oa | (*out_addr & (pg.size - 1));
    }

    return rc;
}

/**
 * @brief 获取当前第二阶段页表的物理地址
 *
 * @return hgatp.PPN 对应的页表物理地址
 */
physical_addr_t arch_mmu_stage2_current_page_table_addr(void)
{
    uint64_t page_table_ppn = csr_read(CSR_HGATP) & HGATP_PPN;
    return page_table_ppn << PAGE_TABLE_PAGE_SIZE_SHIFT;
}

/**
 * @brief 获取当前第二阶段使用的 VMID
 *
 * @return hgatp.VMID 字段的值
 */
uint32_t arch_mmu_stage2_current_vmid(void)
{
    return (csr_read(CSR_HGATP) & HGATP_VMID) >> HGATP_VMID_SHIFT;
}

/**
 * @brief 切换第二阶段页表
 *
 * @param have_vmid 是否使用硬件 VMID（当前未使用，VMID 始终写入 hgatp）
 * @param vmid 虚拟机标识（VMID）
 * @param table_phys 新页表的物理地址
 * @return 成功返回 VMM_OK
 *
 * @details 依据当前第二阶段模式、VMID 和页表物理地址构造 hgatp 并写入 CSR。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int arch_mmu_stage2_change_page_table(bool have_vmid, uint32_t vmid, physical_addr_t table_phys)
{
    uint64_t hgatp;

    hgatp = riscv_stage2_mode << HGATP_MODE_SHIFT;
    hgatp |= ((uint64_t)vmid << HGATP_VMID_SHIFT) & HGATP_VMID;
    hgatp |= (table_phys >> PAGE_TABLE_PAGE_SIZE_SHIFT) & HGATP_PPN;

    csr_write(CSR_HGATP, hgatp);

    return VMM_OK;
}
