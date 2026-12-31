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
 * @file cpu_vcpu_trap.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief VCPU 陷入处理接口
 *
 * @details 定义陷入现场结构、陷入返回码以及陷入重定向、SRET 指令模拟、
 *          页故障/一般故障/虚拟指令故障处理和虚拟中断注入接口。
 */
#ifndef _CPU_VCPU_TRAP_H__
#define _CPU_VCPU_TRAP_H__

#include <vmm_const.h>

/** @name 陷入现场字段偏移
 * 各字段按指针宽度计算偏移，供汇编代码访问陷阱帧。
 * @{
 */
#define RISCV_VCPU_TRAP_SEPC   (0 * __SIZEOF_POINTER__) /**< sepc 字段偏移 */
#define RISCV_VCPU_TRAP_SCAUSE (1 * __SIZEOF_POINTER__) /**< scause 字段偏移 */
#define RISCV_VCPU_TRAP_STVAL  (2 * __SIZEOF_POINTER__) /**< stval 字段偏移 */
#define RISCV_VCPU_TRAP_HTVAL  (3 * __SIZEOF_POINTER__) /**< htval 字段偏移 */
#define RISCV_VCPU_TRAP_HTINST (4 * __SIZEOF_POINTER__) /**< htinst 字段偏移 */
/** @} */

#ifndef __ASSEMBLY__

#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief VCPU 陷入现场
 */
struct cpu_vcpu_trap {
    uint64_t sepc;   /**< 陷入时的客户机 PC */
    uint64_t scause; /**< 陷入原因 */
    uint64_t stval;  /**< 陷入附加信息（故障地址或指令） */
    uint64_t htval;  /**< 嵌套虚拟化下的客户机物理地址信息 */
    uint64_t htinst; /**< 嵌套虚拟化下的陷入指令转换信息 */
};

/** @brief 陷入指令模拟的返回码 */
enum trap_return {
    TRAP_RETURN_OK = 0,       /**< 正常完成，递增 PC 后继续执行 */
    TRAP_RETURN_ILLEGAL_INSN, /**< 向客户机注入非法指令异常 */
    TRAP_RETURN_VIRTUAL_INSN, /**< 向客户机注入虚拟指令异常 */
    TRAP_RETURN_CONTINUE      /**< 不做额外处理，直接继续执行 */
};

/**
 * @brief 更新 VCPU 的陷入现场信息
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 */
void cpu_vcpu_update_trap(vmm_vcpu_t *vcpu, arch_regs_t *regs);

/**
 * @brief 将陷入重定向到客户机 S 模式
 *
 * @param regs 当前的架构寄存器集合
 * @param trap 要注入的陷入信息
 * @param prev_spp 陷入前的 sstatus.SPP 值
 *
 * @details 更新客户机的 sstatus、scause、stval 与 sepc，并把 PC 指向
 *          客户机 S 模式的异常向量。
 */
void cpu_vcpu_redirect_smode_trap(arch_regs_t *regs, struct cpu_vcpu_trap *trap, bool prev_spp);

/**
 * @brief 将陷入重定向到客户机的虚拟 HS 模式
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param trap 要注入的陷入信息
 */
void cpu_vcpu_redirect_trap(vmm_vcpu_t *vcpu, arch_regs_t *regs, struct cpu_vcpu_trap *trap);

/**
 * @brief 模拟客户机的 SRET 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param insn 指令编码
 * @return TRAP_RETURN_xxx 形式的执行结果
 */
int cpu_vcpu_sret_insn(vmm_vcpu_t *vcpu, arch_regs_t *regs, ulong insn);

/**
 * @brief 处理客户机页故障
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param trap 页故障陷入信息
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx 错误码
 */
int cpu_vcpu_page_fault(vmm_vcpu_t *vcpu, arch_regs_t *regs, struct cpu_vcpu_trap *trap);

/**
 * @brief 处理一般陷入
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param trap 一般陷入信息
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx 错误码
 */
int cpu_vcpu_general_fault(vmm_vcpu_t *vcpu, arch_regs_t *regs, struct cpu_vcpu_trap *trap);

/**
 * @brief 处理虚拟指令故障
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param stval 触发故障的指令编码或 stval 值
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx 错误码
 */
int cpu_vcpu_virtual_insn_fault(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint64_t stval);

/**
 * @brief 将虚拟中断以陷入形式重定向到客户机
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param irq 中断编号
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx 错误码
 */
int cpu_vcpu_redirect_vsirq(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint64_t irq);

#endif

#endif
