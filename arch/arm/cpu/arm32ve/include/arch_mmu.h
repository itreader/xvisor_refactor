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

#define cpu_invalid_ipa_guest_tlb(ipa)                                                                                                               \
    do {                                                                                                                                             \
        inv_tlb_guest_allis();                                                                                                                       \
        dsb(ish);                                                                                                                                    \
        isb();                                                                                                                                       \
    } while (0)

#define cpu_invalid_va_hypervisor_tlb(va)                                                                                                            \
    do {                                                                                                                                             \
        inv_tlb_hyp_mvais((va));                                                                                                                     \
        dsb(ish);                                                                                                                                    \
        isb();                                                                                                                                       \
    } while (0)

#define cpu_invalid_all_tlbs()                                                                                                                       \
    do {                                                                                                                                             \
        inv_utlb_all();                                                                                                                              \
        dsb(ish);                                                                                                                                    \
        isb();                                                                                                                                       \
    } while (0)

#define cpu_stage2_ttable_pa() (read_vttbr() & VTTBR_BADDR_MASK)
#define cpu_stage2_vmid()      ((read_vttbr() & VTTBR_VMID_MASK) >> VTTBR_VMID_SHIFT)
#define cpu_stage2_update(ttable_pa, vmid)                                                                                                           \
    do {                                                                                                                                             \
        uint64_t vttbr = 0x0;                                                                                                                        \
        vttbr |= ((uint64_t)(vmid) << VTTBR_VMID_SHIFT) & VTTBR_VMID_MASK;                                                                           \
        vttbr |= (ttable_pa) & VTTBR_BADDR_MASK;                                                                                                     \
        write_vttbr(vttbr);                                                                                                                          \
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
 * @brief 对指定虚拟地址所在缓存行执行清理并无效化（写回并作废数据缓存）
 *
 * @param va 待清理并无效化的虚拟地址
 */
static inline void cpu_mmu_clean_invalidate(void *va)
{
    asm volatile("mcr     p15, 0, %0, c7, c14, 1\t\n"
                 "dsb\t\n"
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
 * @brief 用地址转换（AT）指令测试给定输入地址的嵌套转换结果（arm32ve 占位实现）
 *
 * @param s2_table_pa 第二阶段页表基址（当前占位实现未使用）
 * @param s1_avail 第一阶段页表是否可用（当前占位实现未使用）
 * @param s1_table_pa 第一阶段页表基址（当前占位实现未使用）
 * @param addr 待测试的输入地址（当前占位实现未使用）
 * @param write TRUE 表示测试写访问，FALSE 表示读访问（当前占位实现未使用）
 * @param tp 输出参数，测试结果结构；当前实现仅将所有异常标志置为 FALSE、addr 置 0
 *
 * @note 本函数为未完成实现（TODO），不执行真实地址转换测试
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
static inline void cpu_mmu_at_test_exec(
    physical_addr_t s2_table_pa, bool s1_avail, physical_addr_t s1_table_pa, virtual_addr_t addr, bool write, struct cpu_mmu_at_test_result *tp)
{
    /* TODO: */
    tp->fault             = FALSE;
    tp->fault_s2          = FALSE;
    tp->fault_translation = FALSE;
    tp->fault_access      = FALSE;
    tp->fault_permission  = FALSE;
    tp->fault_unknown     = FALSE;
    tp->addr              = 0x0;
}

#include <mmu_lpae.h>

#endif /* __ARCH_MMU_H__ */
