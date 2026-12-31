/**
 * Copyright (c) 2011-2013 Sting Cheng.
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
 * @file cpu_vcpu_cp14.h
 * @author Sting Cheng (sting.cheng@gmail.com)
 * @author Anup Patel (anup@brainfault.org)
 * @brief Header file for VCPU cp14 (Debug, Trace, and ThumbEE) emulation
 */
#ifndef _CPU_VCPU_CP14_H__
#define _CPU_VCPU_CP14_H__

#include <vmm_char_device.h>
#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief 读取一个 CP14 协处理器（调试、跟踪、ThumbEE）寄存器
 *
 * @param[in] vcpu  发生本次 CP14 访问的 VCPU
 * @param[in] regs  VCPU 的通用寄存器上下文（本函数未使用）
 * @param[in] opc1  CP14 指令编码中的 op1 字段，用于区分调试/跟踪/ThumbEE 组
 * @param[in] opc2  CP14 指令编码中的 op2 字段
 * @param[in] CRn   CP14 指令编码中的 CRn 字段（寄存器编号）
 * @param[in] CRm   CP14 指令编码中的 CRm 字段
 * @param[out] data 读出的寄存器值；寄存器未命中时不被修改
 *
 * @return 成功模拟返回 TRUE；寄存器未实现或 VCPU 无 ThumbEE 特性返回 FALSE
 *
 * @note 目前仅实现 ThumbEE 的 TEECR/TEEHBR，读取宿主硬件后同步到 VCPU 私有上下文
 */
bool cpu_vcpu_cp14_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRn, uint32_t CRm, uint32_t *data);

/**
 * @brief 写入一个 CP14 协处理器（调试、跟踪、ThumbEE）寄存器
 *
 * @param[in] vcpu  发生本次 CP14 访问的 VCPU
 * @param[in] regs  VCPU 的通用寄存器上下文（本函数未使用）
 * @param[in] opc1  CP14 指令编码中的 op1 字段，用于区分调试/跟踪/ThumbEE 组
 * @param[in] opc2  CP14 指令编码中的 op2 字段
 * @param[in] CRn   CP14 指令编码中的 CRn 字段（寄存器编号）
 * @param[in] CRm   CP14 指令编码中的 CRm 字段
 * @param[in] data  要写入寄存器的值
 *
 * @return 成功模拟返回 TRUE；寄存器未实现或 VCPU 无 ThumbEE 特性返回 FALSE
 *
 * @note 目前仅实现 ThumbEE 的 TEECR/TEEHBR，写入宿主硬件后同步更新私有上下文
 */
bool cpu_vcpu_cp14_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRn, uint32_t CRm, uint32_t data);

/**
 * @brief 保存指定 VCPU 的 CP14 上下文
 *
 * @param[in] vcpu 需要保存 CP14 上下文的 VCPU
 *
 * @note 空实现：CP14 访问始终陷入，读写路径已实时同步上下文
 */
void cpu_vcpu_cp14_save(vmm_vcpu_t *vcpu);

/**
 * @brief 恢复指定 VCPU 的 CP14 上下文
 *
 * @param[in] vcpu 需要恢复 CP14 上下文的 VCPU
 *
 * @note 宿主硬件不支持 ThumbEE 时直接返回，否则将 TEECR/TEEHBR 写回硬件
 */
void cpu_vcpu_cp14_restore(vmm_vcpu_t *vcpu);

/**
 * @brief 打印指定 VCPU 的 CP14 上下文
 *
 * @param[in] cdev 用于输出内容的字符设备
 * @param[in] vcpu 需要转储 CP14 上下文的 VCPU
 *
 * @note VCPU 无 ThumbEE 特性时不打印任何内容
 */
void cpu_vcpu_cp14_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu);

/**
 * @brief 初始化指定 VCPU 的 CP14 上下文
 *
 * @param[in] vcpu 需要初始化 CP14 上下文的 VCPU
 *
 * @return 恒返回 VMM_OK
 *
 * @note 宿主硬件不支持 ThumbEE 时会清除 VCPU 的 ARM_FEATURE_THUMB2EE 特性
 */
int cpu_vcpu_cp14_init(vmm_vcpu_t *vcpu);

/**
 * @brief 反初始化指定 VCPU 的 CP14 上下文
 *
 * @param[in] vcpu 需要反初始化 CP14 上下文的 VCPU
 *
 * @return 恒返回 VMM_OK
 */
int cpu_vcpu_cp14_deinit(vmm_vcpu_t *vcpu);

#endif /* _CPU_VCPU_CP14_H__ */
