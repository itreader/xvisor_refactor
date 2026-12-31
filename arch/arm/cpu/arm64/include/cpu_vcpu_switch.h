/**
 * Copyright (c) 2014 Anup Patel.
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
 * @file cpu_vcpu_switch.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Header file for low-level VCPU context switching functions
 */
#ifndef _CPU_VCPU_SWITCH_H__
#define _CPU_VCPU_SWITCH_H__

#include <arch_regs.h>

/**
 * @brief 保存虚拟 CPU 的 EL1/EL0 私有系统寄存器（汇编实现）
 *
 * @param s 系统寄存器上下文，保存 sp_el0/sp_el1、elr_el1、spsr_el1、
 *          sctlr/cpacr/ttbr0/ttbr1/tcr、esr/far/par/mair/vbar、
 *          contextidr、tpidr 以及 AArch32 专用的 spsr_*、dacr32、ifsr32
 *
 * @note ThumbEE 寄存器（teecr32_el1、teehbr32_el1）仅在 ID_PFR0_EL1 表明
 *       硬件支持 ThumbEE 时才保存
 */
void cpu_vcpu_sysregs_regs_save(struct arm_priv_sysregs *s);

/**
 * @brief 恢复虚拟 CPU 的 EL1/EL0 私有系统寄存器（汇编实现）
 *
 * @param s 系统寄存器上下文，从中读回各 EL1/EL0 及 AArch32 专用寄存器
 *
 * @details 恢复前会用上下文中的 midr_el1、mpidr_el1 分别写入 vpidr_el2、
 *          vmpidr_el2，让客户机看到虚拟化的 CPU 标识寄存器。
 * @note  ThumbEE 寄存器仅在硬件支持 ThumbEE 时才恢复
 */
void cpu_vcpu_sysregs_regs_restore(struct arm_priv_sysregs *s);

/**
 * @brief 保存虚拟 CPU 的 VFP/NEON 寄存器（汇编实现）
 *
 * @param vfp VFP 上下文，保存 fpexc32、fpcr、fpsr 以及 q0-q31（即 d0-d31）
 */
void cpu_vcpu_vfp_regs_save(struct arm_priv_vfp *vfp);

/**
 * @brief 恢复虚拟 CPU 的 VFP/NEON 寄存器（汇编实现）
 *
 * @param vfp VFP 上下文，从中读回 q0-q31（即 d0-d31）与 fpsr、fpcr、fpexc32
 *
 * @note 恢复顺序为先浮点数据寄存器、后浮点控制寄存器
 */
void cpu_vcpu_vfp_regs_restore(struct arm_priv_vfp *vfp);

/**
 * @brief 保存虚拟 CPU 的 Pointer Authentication 密钥寄存器（汇编实现）
 *
 * @param ptrauth PTRAUTH 上下文，保存 APA、APB、APDA、APDB、APGA 五组
 *                密钥的低 64 位与高 64 位
 */
void cpu_vcpu_ptrauth_regs_save(struct arm_priv_ptrauth *ptrauth);

/**
 * @brief 恢复虚拟 CPU 的 Pointer Authentication 密钥寄存器（汇编实现）
 *
 * @param ptrauth PTRAUTH 上下文，从中读回 APA、APB、APDA、APDB、APGA
 *                五组密钥并写回对应系统寄存器
 */
void cpu_vcpu_ptrauth_regs_restore(struct arm_priv_ptrauth *ptrauth);

#endif /* _CPU_VCPU_SWITCH_H */
