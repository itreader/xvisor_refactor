/**
 * Copyright (c) 2019 Western Digital Corporation or its affiliates.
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
 * @file cpu_tlb.h
 * @author Anup Patel (anup.patel@wdc.com)
 * @brief RISC-V CPU 的 TLB 刷新接口
 *
 * @details 提供基于 HFENCE.GVMA、HFENCE.VVMA 与 SFENCE.VMA 指令的软件 TLB
 *          刷新封装，用于维护 G 阶段（第二阶段）与 VS 阶段的地址翻译缓存。
 */

#ifndef _CPU_TLB_H__
#define _CPU_TLB_H__

#include <vmm_types.h>

/**
 * @brief 按 VMID 与客户机物理地址刷新第二阶段 TLB 项
 *
 * @param gpa_divby_4 客户机物理地址除以 4 后的值（HFENCE.GVMA 的地址编码方式）
 * @param vmid 虚拟机 ID
 */
void __hfence_gvma_vmid_gpa(uint64_t gpa_divby_4, uint64_t vmid);

/**
 * @brief 按 VMID 刷新第二阶段 TLB 项
 *
 * @param vmid 虚拟机 ID
 */
void __hfence_gvma_vmid(uint64_t vmid);

/**
 * @brief 按客户机物理地址刷新第二阶段 TLB 项
 *
 * @param gpa_divby_4 客户机物理地址除以 4 后的值（HFENCE.GVMA 的地址编码方式）
 */
void __hfence_gvma_gpa(uint64_t gpa_divby_4);

/**
 * @brief 刷新所有可能的第二阶段 TLB 项
 */
void __hfence_gvma_all(void);

/**
 * @brief 按 ASID 与客户机虚拟地址刷新 G 阶段 TLB 项
 *
 * @param va 客户机虚拟地址
 * @param asid 地址空间 ID
 */
void __hfence_vvma_asid_va(uint64_t va, uint64_t asid);

/**
 * @brief 按 ASID 刷新客户机的 G 阶段 TLB 项
 *
 * @param asid 地址空间 ID
 */
void __hfence_vvma_asid(uint64_t asid);

/**
 * @brief 按客户机虚拟地址刷新 G 阶段 TLB 项
 *
 * @param va 客户机虚拟地址
 */
void __hfence_vvma_va(uint64_t va);

/**
 * @brief 刷新当前虚拟机的所有 G 阶段 TLB 项
 */
void __hfence_vvma_all(void);

/**
 * @brief 按 ASID 与虚拟地址刷新 S 阶段 TLB 项
 *
 * @param asid 地址空间 ID
 * @param va 虚拟地址
 */
inline void __sfence_vma_asid_va(uint64_t asid, uint64_t va)
{
    __asm__ __volatile__("sfence.vma %0, %1" : : "r"(va), "r"(asid) : "memory");
}

/**
 * @brief 按 ASID 刷新当前虚拟机的全部 S 阶段 TLB 项
 *
 * @param asid 地址空间 ID
 */
inline void __sfence_vma_asid(uint64_t asid)
{
    __asm__ __volatile__("sfence.vma x0, %1" : : "r"(asid) : "memory");
}

/**
 * @brief 刷新当前虚拟机的全部 S 阶段 TLB 项
 */
inline void __sfence_vma_all(void)
{
    __asm__ __volatile("sfence.vma" : : : "memory");
}

/**
 * @brief 按虚拟地址刷新 S 阶段 TLB 项
 *
 * @param va 虚拟地址
 */
inline void __sfence_vma_va(virtual_addr_t va)
{
    __asm__ __volatile__("sfence.vma %0" : : "r"(va) : "memory");
}
#endif
