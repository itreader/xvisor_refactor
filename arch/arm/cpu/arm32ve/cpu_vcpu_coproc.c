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
#include <cpu_vcpu_cp14.h>
#include <cpu_vcpu_cp15.h>

/**
 * @brief LDC/STC 起始阶段的空操作回调：无条件接受该指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（本实现未使用）
 * @param regs 陷入时的架构寄存器集合（本实现未使用）
 * @param D LDC/STC 扩展操作码中的 D 位（本实现未使用）
 * @param CRd 协处理器目标寄存器编号（本实现未使用）
 * @param uopt 编码中的 U/操作控制位（本实现未使用）
 * @param imm8 LDC/STC 指令的 8 位扩展操作码（本实现未使用）
 * @return 恒返回 TRUE，表示接受该 LDC/STC 指令而不注入未定义指令异常
 */
static bool cpu_vcpu_cpx_ldcstc_accept_nop(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t D, uint32_t CRd, uint32_t uopt, uint32_t imm8)
{
    return TRUE;
}

/**
 * @brief LDC/STC 逐字阶段的空操作回调：立即判定传输完成
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（本实现未使用）
 * @param regs 陷入时的架构寄存器集合（本实现未使用）
 * @param index 块传输中的字索引（本实现未使用）
 * @param D LDC/STC 扩展操作码中的 D 位（本实现未使用）
 * @param CRd 协处理器目标寄存器编号（本实现未使用）
 * @param uopt 编码中的 U/操作控制位（本实现未使用）
 * @param imm8 LDC/STC 指令的 8 位扩展操作码（本实现未使用）
 * @return 恒返回 TRUE，表示块传输立即完成，因而不进行任何字的读写
 */
static bool cpu_vcpu_cpx_ldcstc_done_nop(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t index, uint32_t D, uint32_t CRd, uint32_t uopt, uint32_t imm8)
{
    return TRUE;
}

/**
 * @brief LDC/STC 逐字读取回调：按读零（RAZ）返回数据
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（本实现未使用）
 * @param regs 陷入时的架构寄存器集合（本实现未使用）
 * @param index 块传输中的字索引（本实现未使用）
 * @param D LDC/STC 扩展操作码中的 D 位（本实现未使用）
 * @param CRd 协处理器目标寄存器编号（本实现未使用）
 * @param uopt 编码中的 U/操作控制位（本实现未使用）
 * @param imm8 LDC/STC 指令的 8 位扩展操作码（本实现未使用）
 * @return 恒返回 0x0，即读出的协处理器字始终为零
 */
static uint32_t cpu_vcpu_cpx_ldcstc_read_zero(
    vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t index, uint32_t D, uint32_t CRd, uint32_t uopt, uint32_t imm8)
{
    return 0;
}

/**
 * @brief LDC/STC 逐字写入回调：忽略写入（写忽略 WI）
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（本实现未使用）
 * @param regs 陷入时的架构寄存器集合（本实现未使用）
 * @param index 块传输中的字索引（本实现未使用）
 * @param D LDC/STC 扩展操作码中的 D 位（本实现未使用）
 * @param CRd 协处理器目标寄存器编号（本实现未使用）
 * @param uopt 编码中的 U/操作控制位（本实现未使用）
 * @param imm8 LDC/STC 指令的 8 位扩展操作码（本实现未使用）
 * @param data 待写入协处理器的字（本实现忽略）
 */
static void cpu_vcpu_cpx_ldcstc_ignore_write(
    vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t index, uint32_t D, uint32_t CRd, uint32_t uopt, uint32_t imm8, uint32_t data)
{
}

/**
 * @brief MRRC 双字读取回调：返回两个零字
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（本实现未使用）
 * @param regs 陷入时的架构寄存器集合（本实现未使用）
 * @param opc1 MRRC 操作码 1（本实现未使用）
 * @param CRm 协处理器寄存器 m（本实现未使用）
 * @param data 输出参数，写入第一个数据字，固定为 0x0
 * @param data2 输出参数，写入第二个数据字，固定为 0x0
 * @return 恒返回 TRUE，表示 MRRC 读操作已处理而不注入未定义指令异常
 */
static bool cpu_vcpu_cpx_read2_zero(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t CRm, uint32_t *data, uint32_t *data2)
{
    *data  = 0x0;
    *data2 = 0x0;

    return TRUE;
}

/**
 * @brief MCRR 双字写入回调：忽略写入（写忽略 WI）
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（本实现未使用）
 * @param regs 陷入时的架构寄存器集合（本实现未使用）
 * @param opc1 MCRR 操作码 1（本实现未使用）
 * @param CRm 协处理器寄存器 m（本实现未使用）
 * @param data 第一个数据字（本实现忽略）
 * @param data2 第二个数据字（本实现忽略）
 * @return 恒返回 TRUE，表示 MCRR 写操作已处理而不注入未定义指令异常
 */
static bool cpu_vcpu_cpx_ignore_write2(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t CRm, uint32_t data, uint32_t data2)
{
    return TRUE;
}

/**
 * @brief CDP 数据处理回调：空操作
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（本实现未使用）
 * @param regs 陷入时的架构寄存器集合（本实现未使用）
 * @param opc1 CDP 操作码 1（本实现未使用）
 * @param opc2 CDP 操作码 2（本实现未使用）
 * @param CRd 协处理器目标寄存器（本实现未使用）
 * @param CRn 协处理器寄存器 n（本实现未使用）
 * @param CRm 协处理器寄存器 m（本实现未使用）
 * @return 恒返回 TRUE，表示 CDP 操作已处理而不注入未定义指令异常
 */
static bool cpu_vcpu_cpx_data_process_nop(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRd, uint32_t CRn, uint32_t CRm)
{
    return TRUE;
}

/**
 * @brief MRC 单字读取回调：按读零（RAZ）返回数据
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（本实现未使用）
 * @param regs 陷入时的架构寄存器集合（本实现未使用）
 * @param opc1 MRC 操作码 1（本实现未使用）
 * @param opc2 MRC 操作码 2（本实现未使用）
 * @param CRn 协处理器寄存器 n（本实现未使用）
 * @param CRm 协处理器寄存器 m（本实现未使用）
 * @param data 输出参数，写入读出的协处理器字，固定为 0x0
 * @return 恒返回 TRUE，表示 MRC 读操作已处理而不注入未定义指令异常
 */
static bool cpu_vcpu_cpx_read_zero(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRn, uint32_t CRm, uint32_t *data)
{
    *data = 0x0;
    return TRUE;
}

/**
 * @brief MCR 单字写入回调：忽略写入（写忽略 WI）
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（本实现未使用）
 * @param regs 陷入时的架构寄存器集合（本实现未使用）
 * @param opc1 MCR 操作码 1（本实现未使用）
 * @param opc2 MCR 操作码 2（本实现未使用）
 * @param CRn 协处理器寄存器 n（本实现未使用）
 * @param CRm 协处理器寄存器 m（本实现未使用）
 * @param data 待写入协处理器的字（本实现忽略）
 * @return 恒返回 TRUE，表示 MCR 写操作已处理而不注入未定义指令异常
 */
static bool cpu_vcpu_cpx_ignore_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRn, uint32_t CRm, uint32_t data)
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
     /*
     * Coprocessor 12 is GICv3 sysregs.
     *
     * GICv3 sysregs are not supposed to be emulated.
     *
     * Despite this, some Guest OSes (such as Linux) may
     * try to force enable GICv3 sysregs via ICC_SRE_EL1.SRE
     * bit whenever they see GICv3 capability in processor
     * feature registers. This can be problematic for Guest
     * with GICv2 running on host with GICv3.
     *
     * To handle such Guest OSes, we emulate all GICv3
     * sysregs as RAZ/WI.
     */
        .cpnum         = 12,
     .ldcstc_accept = cpu_vcpu_cpx_ldcstc_accept_nop,
     .ldcstc_done   = cpu_vcpu_cpx_ldcstc_done_nop,
     .ldcstc_read   = cpu_vcpu_cpx_ldcstc_read_zero,
     .ldcstc_write  = cpu_vcpu_cpx_ldcstc_ignore_write,
     .write2        = cpu_vcpu_cpx_ignore_write2,
     .read2         = cpu_vcpu_cpx_read2_zero,
     .data_process  = cpu_vcpu_cpx_data_process_nop,
     .write         = cpu_vcpu_cpx_ignore_write,
     .read          = cpu_vcpu_cpx_read_zero,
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
 * @brief 按编号获取协处理器仿真描述表项
 *
 * @param cpnum 协处理器编号（0 至 CPU_COPROC_COUNT-1）
 * @return 编号有效时返回对应 cpu_vcpu_coproc 表项指针，越界时返回 NULL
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
