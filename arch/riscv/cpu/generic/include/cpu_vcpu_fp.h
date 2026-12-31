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
 * @file cpu_vcpu_fp.h
 * @author Anup Patel (anup.patel@wdc.com)
 * @brief VCPU 浮点（FP）状态管理接口
 *
 * @details 提供 F/D 扩展寄存器状态的复位、保存、恢复与转储接口，
 *          实际保存的寄存器宽度由 VCPU 的 ISA 扩展配置决定。
 */

#ifndef _CPU_VCPU_FP_H__
#define _CPU_VCPU_FP_H__

#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief 复位虚拟 CPU 的浮点状态
 *
 * @param vcpu 目标虚拟 CPU
 *
 * @details 根据 VCPU 是否支持 F/D 扩展设置 sstatus.FS，并清空浮点私有区。
 */
void cpu_vcpu_fp_reset(vmm_vcpu_t *vcpu);

/**
 * @brief 保存客户机的浮点寄存器
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 *
 * @details 嵌套虚拟化开启时总是保存；否则仅在 sstatus.FS 为脏时惰性保存，
 *          保存后把 FS 标记为干净。
 */
void cpu_vcpu_fp_save(vmm_vcpu_t *vcpu, arch_regs_t *regs);

/**
 * @brief 恢复客户机的浮点寄存器
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 *
 * @details 嵌套虚拟化开启时总是恢复；否则仅在浮点状态未关闭时惰性恢复，
 *          恢复后把 FS 标记为干净。
 */
void cpu_vcpu_fp_restore(vmm_vcpu_t *vcpu, arch_regs_t *regs);

/**
 * @brief 转储客户机的浮点寄存器内容
 *
 * @param cdev 用于输出的字符设备
 * @param vcpu 目标虚拟 CPU
 */
void cpu_vcpu_fp_dump_regs(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu);

#endif
