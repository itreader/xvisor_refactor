/**
 * Copyright (c) 2020 Anup Patel.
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
 * @file arch_mmu.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Arch MMU interface header
 */

#ifndef __ARCH_MMU_H__
#define __ARCH_MMU_H__

#include <arch_barrier.h>
#include <cpu_cache.h>
#include <cpu_inline_asm.h>

#define cpu_invalid_ipa_guest_tlb(ipa)    inv_tlb_guest_allis()
#define cpu_invalid_va_hypervisor_tlb(va) inv_tlb_hyp_vais((va))
#define cpu_invalid_all_tlbs()            inv_tlb_hyp_all()

#define cpu_stage2_ttable_pa()            (mrs(vttbr_el2) & VTTBR_BADDR_MASK)
#define cpu_stage2_vmid()                 ((mrs(vttbr_el2) & VTTBR_VMID_MASK) >> VTTBR_VMID_SHIFT)
#define cpu_stage2_update(ttable_pa, vmid)                                                                                                           \
    do {                                                                                                                                             \
        uint64_t vttbr = 0x0;                                                                                                                        \
        vttbr |= ((uint64_t)(vmid) << VTTBR_VMID_SHIFT) & VTTBR_VMID_MASK;                                                                           \
        vttbr |= (ttable_pa) & VTTBR_BADDR_MASK;                                                                                                     \
        msr(vttbr_el2, vttbr);                                                                                                                       \
    } while (0);

/**
 * @brief 同步页表项写入，保证后续访存能看到刚写入的转换表项
 *
 * @param tte 页表项指针（当前实现仅执行共享存储域屏障，未使用该参数）
 */
static inline void cpu_mmu_sync_tte(uint64_t *tte)
{
    dsb(ishst);
}

/**
 * @brief 对指定虚拟地址所在缓存行执行清理并无效化（按 VA 写回并作废数据缓存）
 *
 * @param va 待清理并无效化的虚拟地址
 */
static inline void cpu_mmu_clean_invalidate(void *va)
{
    asm volatile("dc civac, %0\t\n"
                 "dsb sy\t\n"
                 "isb\t\n"
                 :
                 : "r"((uint64_t)va));
}

/**
 * @brief 无效化指定虚拟地址区间的数据缓存
 *
 * @param start 区间起始虚拟地址
 * @param size  区间长度（字节数），从 start 开始逐行作废
 */
static inline void cpu_mmu_invalidate_range(virtual_addr_t start, virtual_addr_t size)
{
    invalidate_dcache_mva_range(start, start + size);
}

struct cpu_mmu_at_test_result {
    bool            fault;
    bool            fault_s2;
    bool            fault_translation;
    bool            fault_access;
    bool            fault_permission;
    bool            fault_unknown;
    physical_addr_t addr;
};

/**
 * @brief 用硬件地址转换（AT）指令测试给定输入地址的两阶段嵌套转换结果
 *
 * @param s2_table_pa 第二阶段页表基址，写入 VTTBR_EL2 供本次转换使用
 * @param s1_avail 第一阶段页表是否可用；FALSE 时清空 EL1 转换相关寄存器只测第二阶段
 * @param s1_table_pa 第一阶段页表基址，s1_avail 为 TRUE 时写入 TTBR0_EL1
 * @param addr 待测试的输入地址
 * @param write TRUE 表示测试写访问（AT S1E1WR），FALSE 表示读访问（AT S1E1R）
 * @param tp 输出参数，回填转换是否异常、异常类别（翻译/访问/权限/未知、是否二阶段）及命中时的输出物理地址
 *
 * @note 测试前后保存并恢复 EL1/EL2 系统寄存器；结束时因 AT 指令污染 TLB，
 *       会作废全部 Host 与 Guest TLB 表项
 */
static inline void cpu_mmu_at_test_exec(
    physical_addr_t s2_table_pa, bool s1_avail, physical_addr_t s1_table_pa, virtual_addr_t addr, bool write, struct cpu_mmu_at_test_result *tp)
{
    uint64_t        par;
    uint64_t        t_vttbr_el2, t_hcr_el2;
    uint64_t        t_par_el1, t_mair_el1, t_tcr_el1, t_ttbr0_el1, t_sctlr_el1;
    extern uint64_t __mair_set, __tcr_set, v8_crval[2];

    tp->fault             = FALSE;
    tp->fault_s2          = FALSE;
    tp->fault_translation = FALSE;
    tp->fault_access      = FALSE;
    tp->fault_permission  = FALSE;
    tp->fault_unknown     = FALSE;
    tp->addr              = 0x0;

    t_mair_el1            = mrs(mair_el1);
    t_tcr_el1             = mrs(tcr_el1);
    t_ttbr0_el1           = mrs(ttbr0_el1);
    t_sctlr_el1           = mrs(sctlr_el1);
    t_vttbr_el2           = mrs(vttbr_el2);
    t_hcr_el2             = mrs(hcr_el2);
    t_par_el1             = mrs(par_el1);

    cpu_stage2_update(s2_table_pa, 0);

    if (s1_avail) {
        msr(mair_el1, __mair_set);
        msr(tcr_el1, (__tcr_set & (TCR_T0SZ_MASK | TCR_IRGN0_MASK | TCR_ORGN0_MASK | TCR_SH0_MASK | TCR_TG0_MASK)));
        msr(ttbr0_el1, s1_table_pa);
        msr(sctlr_el1, ((t_sctlr_el1 & ~v8_crval[0]) | v8_crval[1]));
    } else {
        msr(mair_el1, 0x0);
        msr(tcr_el1, 0x0);
        msr(ttbr0_el1, 0x0);
        msr(sctlr_el1, 0x0);
    }

    msr(hcr_el2, HCR_DEFAULT_BITS | HCR_RW_MASK);

    msr(par_el1, 0x0);

    if (write) {
        virtualAddr_to_physicalAddr_at(VA2PA_STAGE12, VA2PA_EL1, VA2PA_WR, addr);
    } else {
        virtualAddr_to_physicalAddr_at(VA2PA_STAGE12, VA2PA_EL1, VA2PA_RD, addr);
    }

    par       = mrs(par_el1);

    tp->fault = (par & 0x01) ? TRUE : FALSE;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (tp->fault) {
        tp->fault_s2 = (par & 0x200) ? TRUE : FALSE;

        switch ((par >> 1) & 0x3f) {
            case 0b000100:
            case 0b000101:
            case 0b000110:
            case 0b000111:
                tp->fault_translation = TRUE;
                break;

            case 0b001001:
            case 0b001010:
            case 0b001011:
                tp->fault_access = TRUE;
                break;

            case 0b001101:
            case 0b001110:
            case 0b001111:
                tp->fault_permission = TRUE;
                break;

            default:
                tp->fault_unknown = TRUE;
                break;
        };
    } else {
        tp->addr = par & 0x000FFFFFFFFFF000ULL;
        tp->addr |= (addr & 0xFFFULL);
    }

    msr(par_el1, t_par_el1);
    msr(hcr_el2, t_hcr_el2);
    msr(mair_el1, t_mair_el1);
    msr(tcr_el1, t_tcr_el1);
    msr(ttbr0_el1, t_ttbr0_el1);
    msr(sctlr_el1, t_sctlr_el1);
    msr(vttbr_el2, t_vttbr_el2);

    /*
     * We polluted TLB by running AT instructions so let's cleanup by
     * invalidating all Guest and Host TLB entries.
     */
    inv_tlb_hyp_all();
    inv_tlb_guest_allis();
}

#include <mmu_lpae.h>

#endif /* __ARCH_MMU_H__ */
