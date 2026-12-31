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
 * @file cpu_vcpu_cp15.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Header File for VCPU cp15 emulation
 */
#ifndef _CPU_VCPU_CP15_H__
#define _CPU_VCPU_CP15_H__

#include <vmm_char_device.h>
#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief 读取一个 CP15 协处理器寄存器
 *
 * @param[in] vcpu  发生本次 CP15 访问的 VCPU
 * @param[in] regs  VCPU 的通用寄存器上下文（本函数未使用）
 * @param[in] opc1  CP15 指令编码中的 op1 字段
 * @param[in] opc2  CP15 指令编码中的 op2 字段
 * @param[in] CRn   CP15 指令编码中的 CRn 字段（寄存器编号）
 * @param[in] CRm   CP15 指令编码中的 CRm 字段
 * @param[out] data 读出的寄存器值，进入函数时先清零，未命中时保持 0
 *
 * @return 成功模拟返回 TRUE；寄存器未实现返回 FALSE 并打印无效指令提示
 *
 * @note 建模 ACTLR、c9 缓存锁定/性能监控私有副本及 c15 的 PCR/CBAR 等组合
 */
bool cpu_vcpu_cp15_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRn, uint32_t CRm, uint32_t *data);

/**
 * @brief 写入一个 CP15 协处理器寄存器
 *
 * @param[in] vcpu  发生本次 CP15 访问的 VCPU
 * @param[in] regs  VCPU 的通用寄存器上下文（本函数未使用）
 * @param[in] opc1  CP15 指令编码中的 op1 字段
 * @param[in] opc2  CP15 指令编码中的 op2 字段
 * @param[in] CRn   CP15 指令编码中的 CRn 字段（寄存器编号）
 * @param[in] CRm   CP15 指令编码中的 CRm 字段
 * @param[in] data  要写入寄存器的值，set/way 缓存操作时作为操作数
 *
 * @return 成功模拟返回 TRUE；寄存器未实现返回 FALSE 并打印无效指令提示
 *
 * @note c7 的 DCCISW/DCCSW 会标记其它宿主 CPU 需要刷新数据缓存并转发到硬件
 */
bool cpu_vcpu_cp15_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRn, uint32_t CRm, uint32_t data);

/**
 * @brief 保存指定 VCPU 的 CP15 上下文
 *
 * @param[in] vcpu 需要保存 CP15 上下文的 VCPU
 *
 * @note 通过汇编例程将宿主硬件中的 CP15 寄存器状态收拢到私有上下文
 */
void cpu_vcpu_cp15_save(vmm_vcpu_t *vcpu);

/**
 * @brief 恢复指定 VCPU 的 CP15 上下文
 *
 * @param[in] vcpu 需要恢复 CP15 上下文的 VCPU
 *
 * @note 恢复 VPIDR/VMPIDR 及其余 CP15 寄存器；若本宿主 CPU 被标记则整体刷新数据缓存
 */
void cpu_vcpu_cp15_restore(vmm_vcpu_t *vcpu);

/**
 * @brief 打印指定 VCPU 的 CP15 上下文
 *
 * @param[in] cdev 用于输出内容的字符设备
 * @param[in] vcpu 需要转储 CP15 上下文的 VCPU
 *
 * @note 按标识/控制/MMU/异常状态/地址转换/缓存锁定/性能监控/TLS 分组打印
 */
void cpu_vcpu_cp15_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu);

/**
 * @brief 初始化指定 VCPU 的 CP15 上下文
 *
 * @param[in] vcpu   需要初始化 CP15 上下文的 VCPU
 * @param[in] cpuid  客户机模拟的 ARM CPU 标识（ARM_CPUID_* 常量）
 *
 * @return 恒返回 VMM_OK
 *
 * @note 标识与缓存配置寄存器随后会用宿主硬件值覆盖，使客户机看到与宿主一致的能力
 */
int cpu_vcpu_cp15_init(vmm_vcpu_t *vcpu, uint32_t cpuid);

/**
 * @brief 反初始化指定 VCPU 的 CP15 上下文
 *
 * @param[in] vcpu 需要反初始化 CP15 上下文的 VCPU
 *
 * @return 恒返回 VMM_OK
 */
int cpu_vcpu_cp15_deinit(vmm_vcpu_t *vcpu);

#endif /* _CPU_VCPU_CP15_H__ */
