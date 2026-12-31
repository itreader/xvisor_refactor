/**
 * Copyright (c) 2019 Anup Patel.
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
 * @file cpu_vcpu_rvv.h
 * @author Jaromir Mikusik
 * @brief VCPU 向量（RVV）状态管理接口
 *
 * @details 提供 V 扩展向量寄存器及 vtype/vl 等向量 CSR 的复位、保存、
 *          恢复与转储接口；向量上下文仅在 V 扩展可用时分配和切换。
 */

#ifndef _CPU_VCPU_RVV_H__
#define _CPU_VCPU_RVV_H__

#include <vmm_types.h>
#include <vmm_manager.h>

/**
 * @brief 复位虚拟 CPU 的向量状态
 *
 * @param vcpu 目标虚拟 CPU
 *
 * @details 设置 sstatus.VS，清零向量 CSR，并清空已分配的向量寄存器。
 */
void cpu_vcpu_rvv_reset(vmm_vcpu_t *vcpu);

/**
 * @brief 初始化虚拟 CPU 的向量状态
 *
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，内存分配失败返回 VMM_ERR_NOMEM
 */
int cpu_vcpu_rvv_init(vmm_vcpu_t *vcpu);

/**
 * @brief 释放虚拟 CPU 的向量状态
 *
 * @param vcpu 目标虚拟 CPU
 */
void cpu_vcpu_rvv_deinit(vmm_vcpu_t *vcpu);

/**
 * @brief 保存客户机的向量寄存器
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 *
 * @details 嵌套虚拟化开启时总是保存；否则仅在 sstatus.VS 为脏时惰性保存，
 *          保存后把 VS 标记为干净。
 */
void cpu_vcpu_rvv_save(vmm_vcpu_t *vcpu, arch_regs_t *regs);

/**
 * @brief 恢复客户机的向量寄存器
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 *
 * @details 嵌套虚拟化开启时总是恢复；否则仅在向量状态未关闭时惰性恢复，
 *          恢复后把 VS 标记为干净。
 */
void cpu_vcpu_rvv_restore(vmm_vcpu_t *vcpu, arch_regs_t *regs);

/**
 * @brief 转储客户机的向量寄存器内容
 *
 * @param cdev 用于输出的字符设备
 * @param vcpu 目标虚拟 CPU
 */
void cpu_vcpu_rvv_dump_regs(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu);

#endif
