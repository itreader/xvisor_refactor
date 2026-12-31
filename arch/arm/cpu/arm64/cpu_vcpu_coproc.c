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
 * @file cpu_vcpu_coproc.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief source file for coprocessor access
 */

#include <cpu_defines.h>
#include <cpu_vcpu_coproc.h>
#include <cpu_vcpu_sysregs.h>

/**
 * @brief LDC/STC 指令的接受性检查空操作回调
 *
 * @param vcpu 产生协处理器陷入的虚拟 CPU（当前未使用）
 * @param regs 客户机寄存器上下文（当前未使用）
 * @param D 指令中的双字（double-word）传输位（当前未使用）
 * @param CRd 协处理器目标寄存器编号（当前未使用）
 * @param uopt 未分配操作编码标志（P=0 且 W=0 且 U=1 时为真）（当前未使用）
 * @param imm8 指令中的 8 位立即数（当前未使用）
 * @return 恒为 TRUE，即无条件接受该 LDC/STC 指令
 */
static bool cpu_vcpu_cpx_ldcstc_accept_nop(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t D, uint32_t CRd, uint32_t uopt, uint32_t imm8)
{
    return TRUE;
}

/**
 * @brief LDC/STC 传输完成判断的空操作回调
 *
 * @param vcpu 产生协处理器陷入的虚拟 CPU（当前未使用）
 * @param regs 客户机寄存器上下文（当前未使用）
 * @param index 当前正在传输的协处理器寄存器序号（当前未使用）
 * @param D 指令中的双字（double-word）传输位（当前未使用）
 * @param CRd 协处理器目标寄存器编号（当前未使用）
 * @param uopt 未分配操作编码标志（当前未使用）
 * @param imm8 指令中的 8 位立即数（当前未使用）
 * @return 恒为 TRUE，即首个寄存器传输后即视为完成
 */
static bool cpu_vcpu_cpx_ldcstc_done_nop(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t index, uint32_t D, uint32_t CRd, uint32_t uopt, uint32_t imm8)
{
    return TRUE;
}

/**
 * @brief LDC/STC 协处理器寄存器读取的恒零回调
 *
 * @param vcpu 产生协处理器陷入的虚拟 CPU（当前未使用）
 * @param regs 客户机寄存器上下文（当前未使用）
 * @param index 当前正在读取的协处理器寄存器序号（当前未使用）
 * @param D 指令中的双字（double-word）传输位（当前未使用）
 * @param CRd 协处理器目标寄存器编号（当前未使用）
 * @param uopt 未分配操作编码标志（当前未使用）
 * @param imm8 指令中的 8 位立即数（当前未使用）
 * @return 恒为 0，即该协处理器寄存器读出的值总是零
 */
static uint32_t cpu_vcpu_cpx_ldcstc_read_zero(
    vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t index, uint32_t D, uint32_t CRd, uint32_t uopt, uint32_t imm8)
{
    return 0;
}

/**
 * @brief LDC/STC 协处理器寄存器写入的忽略回调
 *
 * @param vcpu 产生协处理器陷入的虚拟 CPU（未使用）
 * @param regs 客户机寄存器上下文（未使用）
 * @param index 当前正在传输的协处理器寄存器序号（未使用）
 * @param D 指令中的双字（double-word）传输位（未使用）
 * @param CRd 协处理器目标寄存器编号（未使用）
 * @param uopt 未分配操作编码标志（未使用）
 * @param imm8 指令中的 8 位立即数（未使用）
 * @param data 客户机试图写入协处理器的数据（未使用）
 *
 * @details 空实现：写入数据被直接丢弃，不产生任何副作用。
 */
static void cpu_vcpu_cpx_ldcstc_ignore_write(
    vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t index, uint32_t D, uint32_t CRd, uint32_t uopt, uint32_t imm8, uint32_t data)
{
}

/**
 * @brief MRRC 双寄存器读取的恒零回调
 *
 * @param vcpu 产生协处理器陷入的虚拟 CPU（未使用）
 * @param regs 客户机寄存器上下文（未使用）
 * @param opc1 指令 OP2 字段的操作编码（未使用）
 * @param CRm 协处理器寄存器编号（未使用）
 * @param data 输出参数，第一个寄存器读出的值，置为 0
 * @param data2 输出参数，第二个寄存器读出的值，置为 0
 * @return 恒为 TRUE，即读操作总是被接受，不会触发未定义指令异常
 */
static bool cpu_vcpu_cpx_read2_zero(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t CRm, uint32_t *data, uint32_t *data2)
{
    *data  = 0x0;
    *data2 = 0x0;

    return TRUE;
}

/**
 * @brief MCRR 双寄存器写入的忽略回调
 *
 * @param vcpu 产生协处理器陷入的虚拟 CPU（未使用）
 * @param regs 客户机寄存器上下文（未使用）
 * @param opc1 指令 OP2 字段的操作编码（未使用）
 * @param CRm 协处理器寄存器编号（未使用）
 * @param data 客户机写入的第一个数据字（被丢弃）
 * @param data2 客户机写入的第二个数据字（被丢弃）
 * @return 恒为 TRUE，即写操作总是被接受，不会触发未定义指令异常
 */
static bool cpu_vcpu_cpx_ignore_write2(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t CRm, uint32_t data, uint32_t data2)
{
    return TRUE;
}

/**
 * @brief CDP 协处理器数据操作的空操作回调
 *
 * @param vcpu 产生协处理器陷入的虚拟 CPU（未使用）
 * @param regs 客户机寄存器上下文（未使用）
 * @param opc1 指令 OP1 字段的操作编码（未使用）
 * @param opc2 指令 OP2 字段的操作编码（未使用）
 * @param CRd 协处理器目标寄存器编号（未使用）
 * @param CRn 协处理器源寄存器编号（未使用）
 * @param CRm 协处理器附加寄存器编号（未使用）
 * @return 恒为 TRUE，即数据操作被接受但不产生任何效果
 */
static bool cpu_vcpu_cpx_data_process_nop(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRd, uint32_t CRn, uint32_t CRm)
{
    return TRUE;
}

static struct cpu_vcpu_coproc cp_array[CPU_COPROC_COUNT] = {
    {
     .cpnum         = 0,
     .ldcstc_accept = NULL,
     .ldcstc_done   = NULL,
     .ldcstc_read   = NULL,
     .ldcstc_write  = NULL,
     .write2        = NULL,
     .read2         = NULL,
     .data_process  = NULL,
     .write         = NULL,
     .read          = NULL,
     },
    {
     .cpnum         = 1,
     .ldcstc_accept = NULL,
     .ldcstc_done   = NULL,
     .ldcstc_read   = NULL,
     .ldcstc_write  = NULL,
     .write2        = NULL,
     .read2         = NULL,
     .data_process  = NULL,
     .write         = NULL,
     .read          = NULL,
     },
    {
     .cpnum         = 2,
     .ldcstc_accept = NULL,
     .ldcstc_done   = NULL,
     .ldcstc_read   = NULL,
     .ldcstc_write  = NULL,
     .write2        = NULL,
     .read2         = NULL,
     .data_process  = NULL,
     .write         = NULL,
     .read          = NULL,
     },
    {
     .cpnum         = 3,
     .ldcstc_accept = NULL,
     .ldcstc_done   = NULL,
     .ldcstc_read   = NULL,
     .ldcstc_write  = NULL,
     .write2        = NULL,
     .read2         = NULL,
     .data_process  = NULL,
     .write         = NULL,
     .read          = NULL,
     },
    {
     .cpnum         = 4,
     .ldcstc_accept = NULL,
     .ldcstc_done   = NULL,
     .ldcstc_read   = NULL,
     .ldcstc_write  = NULL,
     .write2        = NULL,
     .read2         = NULL,
     .data_process  = NULL,
     .write         = NULL,
     .read          = NULL,
     },
    {
     .cpnum         = 5,
     .ldcstc_accept = NULL,
     .ldcstc_done   = NULL,
     .ldcstc_read   = NULL,
     .ldcstc_write  = NULL,
     .write2        = NULL,
     .read2         = NULL,
     .data_process  = NULL,
     .write         = NULL,
     .read          = NULL,
     },
    {
     .cpnum         = 6,
     .ldcstc_accept = NULL,
     .ldcstc_done   = NULL,
     .ldcstc_read   = NULL,
     .ldcstc_write  = NULL,
     .write2        = NULL,
     .read2         = NULL,
     .data_process  = NULL,
     .write         = NULL,
     .read          = NULL,
     },
    {
     .cpnum         = 7,
     .ldcstc_accept = NULL,
     .ldcstc_done   = NULL,
     .ldcstc_read   = NULL,
     .ldcstc_write  = NULL,
     .write2        = NULL,
     .read2         = NULL,
     .data_process  = NULL,
     .write         = NULL,
     .read          = NULL,
     },
    {
     .cpnum         = 8,
     .ldcstc_accept = NULL,
     .ldcstc_done   = NULL,
     .ldcstc_read   = NULL,
     .ldcstc_write  = NULL,
     .write2        = NULL,
     .read2         = NULL,
     .data_process  = NULL,
     .write         = NULL,
     .read          = NULL,
     },
    {
     .cpnum         = 9,
     .ldcstc_accept = NULL,
     .ldcstc_done   = NULL,
     .ldcstc_read   = NULL,
     .ldcstc_write  = NULL,
     .write2        = NULL,
     .read2         = NULL,
     .data_process  = NULL,
     .write         = NULL,
     .read          = NULL,
     },
    {.cpnum         = 10,
     .ldcstc_accept = NULL,
     .ldcstc_done   = NULL,
     .ldcstc_read   = NULL,
     .ldcstc_write  = NULL,
     .write2        = NULL,
     .read2         = NULL,
     .data_process  = NULL,
     .write         = NULL,
     .read          = NULL},
    {
     .cpnum         = 11,
     .ldcstc_accept = NULL,
     .ldcstc_done   = NULL,
     .ldcstc_read   = NULL,
     .ldcstc_write  = NULL,
     .write2        = NULL,
     .read2         = NULL,
     .data_process  = NULL,
     .write         = NULL,
     .read          = NULL,
     },
    {
     .cpnum         = 12,
     .ldcstc_accept = NULL,
     .ldcstc_done   = NULL,
     .ldcstc_read   = NULL,
     .ldcstc_write  = NULL,
     .write2        = NULL,
     .read2         = NULL,
     .data_process  = NULL,
     .write         = NULL,
     .read          = NULL,
     },
    {
     .cpnum         = 13,
     .ldcstc_accept = NULL,
     .ldcstc_done   = NULL,
     .ldcstc_read   = NULL,
     .ldcstc_write  = NULL,
     .write2        = NULL,
     .read2         = NULL,
     .data_process  = NULL,
     .write         = NULL,
     .read          = NULL,
     },
    {
     .cpnum         = 14,
     .ldcstc_accept = cpu_vcpu_cpx_ldcstc_accept_nop,
     .ldcstc_done   = cpu_vcpu_cpx_ldcstc_done_nop,
     .ldcstc_read   = cpu_vcpu_cpx_ldcstc_read_zero,
     .ldcstc_write  = cpu_vcpu_cpx_ldcstc_ignore_write,
     .write2        = cpu_vcpu_cpx_ignore_write2,
     .read2         = cpu_vcpu_cpx_read2_zero,
     .data_process  = cpu_vcpu_cpx_data_process_nop,
     .write         = &cpu_vcpu_cp14_write,
     .read          = &cpu_vcpu_cp14_read,
     },
    {
     .cpnum         = 15,
     .ldcstc_accept = cpu_vcpu_cpx_ldcstc_accept_nop,
     .ldcstc_done   = cpu_vcpu_cpx_ldcstc_done_nop,
     .ldcstc_read   = cpu_vcpu_cpx_ldcstc_read_zero,
     .ldcstc_write  = cpu_vcpu_cpx_ldcstc_ignore_write,
     .write2        = cpu_vcpu_cpx_ignore_write2,
     .read2         = cpu_vcpu_cpx_read2_zero,
     .data_process  = cpu_vcpu_cpx_data_process_nop,
     .write         = &cpu_vcpu_cp15_write,
     .read          = &cpu_vcpu_cp15_read,
     },
};

/**
 * @brief 按编号获取协处理器描述结构
 *
 * @param cpnum 协处理器编号（0 ~ CPU_COPROC_COUNT-1）
 * @return 编号有效时返回 cp_array 中对应的协处理器结构指针；越界时返回 NULL
 */
struct cpu_vcpu_coproc *cpu_vcpu_coproc_get(uint32_t cpnum)
{
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (cpnum < CPU_COPROC_COUNT) {
        return &cp_array[cpnum];
    }

    return NULL;
}
