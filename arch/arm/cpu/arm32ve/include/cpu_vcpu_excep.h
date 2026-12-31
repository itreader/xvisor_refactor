/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file cpu_vcpu_excep.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Header file for VCPU exception handling
 */
#ifndef _CPU_VCPU_EXCEP_H__
#define _CPU_VCPU_EXCEP_H__

#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief 处理 Stage-2 指令中止（instruction abort）异常
 *
 * @param vcpu 触发异常的虚拟 CPU
 * @param regs 虚拟 CPU 的通用寄存器上下文
 * @param il 触发异常的指令长度标志（本函数未使用）
 * @param iss HSR 的异常二级状态字段，取其 FSR 判断故障类型
 * @param ifar 硬件 HIFAR 捕获的取指故障虚拟地址（本函数未使用）
 * @param fipa 硬件捕获的故障 IPA（Guest 物理地址）
 * @return Level1/2/3 转换故障时返回 Stage-2 建页结果；其它故障类型返回 VMM_ERR_FAIL
 *
 * @details 仅处理 Level1/2/3 转换故障，转调 cpu_vcpu_stage2_map() 为
 *          该 IPA 建立 Stage-2 映射；其余故障类型不做处理。
 */
int cpu_vcpu_inst_abort(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, virtual_addr_t ifar, physical_addr_t fipa);

/**
 * @brief 处理 Stage-2 数据中止（data abort）异常
 *
 * @param vcpu 触发异常的虚拟 CPU
 * @param regs 虚拟 CPU 的通用寄存器上下文
 * @param il 触发异常的指令长度标志，传递给 load/store 模拟例程
 * @param iss HSR 的异常二级状态字段，其 FSR 判断故障类型，ISV/WNR 判断访问方向
 * @param dfar 硬件 HDFAR 捕获的数据故障虚拟地址（本函数未使用）
 * @param fipa 硬件捕获的故障 IPA（Guest 物理地址）
 * @return 处理成功返回 VMM_OK，失败返回 VMM_ERR_FAIL 或底层映射错误码
 *
 * @details Level1/2/3 转换故障走 cpu_vcpu_stage2_map() 建页；
 *          Level1/2/3 访问故障中，若 ISS 未提供有效指令信息（ISV 为 0），
 *          则通过非安全侧地址翻译取回触发故障的指令并交由
 *          emulate_thumb_inst()/emulate_arm_inst() 模拟；否则按 WNR 位
 *          分别转调 cpu_vcpu_emulate_store()/cpu_vcpu_emulate_load()。
 *          其它故障类型返回失败。
 */
int cpu_vcpu_data_abort(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, virtual_addr_t dfar, physical_addr_t fipa);

#endif /* _CPU_VCPU_EXCEP_H__ */
