/**
 * Copyright (c) 2013 Sukanto Ghosh.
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
 * @file cpu_vcpu_mem.h
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief Header File for VCPU memory read/write emulation
 */
#ifndef _CPU_VCPU_MEM_H__
#define _CPU_VCPU_MEM_H__

#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief 读取 VCPU 客户机内存（按字节宽度仿存）
 *
 * @param vcpu 发起访存的 VCPU
 * @param regs 该 VCPU 的寄存器组，用于判定访存端序
 * @param addr 客户机虚拟地址，先经 AT 转换为客户机物理地址再仿存
 * @param dst 读取结果落地缓冲区
 * @param dst_len 读取字节数，仅支持 1/2/4，其它长度返回失败
 * @param force_unprivate 是否强制按非私有内存处理（当前实现未使用）
 * @return VMM_OK 读取成功；其它值为设备仿存或长度非法返回的错误码
 */
int cpu_vcpu_mem_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, virtual_addr_t addr, void *dst, uint32_t dst_len, bool force_unprivate);

/**
 * @brief 写入 VCPU 客户机内存（按字节宽度仿存）
 *
 * @param vcpu 发起访存的 VCPU
 * @param regs 该 VCPU 的寄存器组，用于判定访存端序
 * @param addr 客户机虚拟地址，先经 AT 转换为客户机物理地址再仿存
 * @param src 待写入数据的来源缓冲区
 * @param src_len 写入字节数，仅支持 1/2/4，其它长度返回失败
 * @param force_unprivate 是否强制按非私有内存处理（当前实现未使用）
 * @return VMM_OK 写入成功；其它值为设备仿存或长度非法返回的错误码
 */
int cpu_vcpu_mem_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, virtual_addr_t addr, void *src, uint32_t src_len, bool force_unprivate);

/**
 * @brief 独占读取（Read-Exclusive）VCPU 客户机内存
 *
 * @param vcpu 发起访存的 VCPU（当前实现未使用）
 * @param regs 该 VCPU 的寄存器组（当前实现未使用）
 * @param addr 客户机虚拟地址（当前实现未使用）
 * @param dst 读取结果落地缓冲区（当前实现未使用）
 * @param dst_len 读取字节数（当前实现未使用）
 * @param force_unprivate 是否强制按非私有内存处理（当前实现未使用）
 * @return 固定返回 VMM_ERR_FAIL（本架构未实现独占读）
 */
int cpu_vcpu_mem_readex(vmm_vcpu_t *vcpu, arch_regs_t *regs, virtual_addr_t addr, void *dst, uint32_t dst_len, bool force_unprivate);

/**
 * @brief 独占写入（Write-Exclusive）VCPU 客户机内存
 *
 * @param vcpu 发起访存的 VCPU（当前实现未使用）
 * @param regs 该 VCPU 的寄存器组（当前实现未使用）
 * @param addr 客户机虚拟地址（当前实现未使用）
 * @param src 待写入数据的来源缓冲区（当前实现未使用）
 * @param src_len 写入字节数（当前实现未使用）
 * @param force_unprivate 是否强制按非私有内存处理（当前实现未使用）
 * @return 固定返回 VMM_ERR_FAIL（本架构未实现独占写）
 */
int cpu_vcpu_mem_writeex(vmm_vcpu_t *vcpu, arch_regs_t *regs, virtual_addr_t addr, void *src, uint32_t src_len, bool force_unprivate);

#endif /* _CPU_VCPU_MEM_H */
