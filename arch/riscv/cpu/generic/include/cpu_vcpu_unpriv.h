/**
 * Copyright (c) 2019 Western Digital Corporation or its affiliates.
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
 * @file cpu_vcpu_unpriv.h
 * @author Anup Patel (anup.patel@wdc.com)
 * @brief RISC-V 非特权访问例程接口
 *
 * @details 通过 HLV/HSV 系列指令在客户机地址空间中读取指令或数据；
 *          访问失败时把陷入现场记录到 struct cpu_vcpu_trap，而不是让主机
 *          陷入无法恢复的状态。这些例程只能在正常上下文中调用。
 */

#ifndef __CPU_VCPU_UNPRIV_H__
#define __CPU_VCPU_UNPRIV_H__

#include <vmm_types.h>

struct cpu_vcpu_trap;

/**
 * @brief 非特权访问的底层陷入处理入口
 *
 * @note 该处理入口会破坏 T0 与 T1 寄存器，并使用 T0 作为临时寄存器；
 *       进入时要求 T1 指向 struct cpu_vcpu_trap。
 */
void __cpu_vcpu_unpriv_trap_handler(void);

/**
 * @brief 从客户机内存读取一条指令
 *
 * @param guest_addr 客户机虚拟地址
 * @param trap 用于返回访问失败时陷入信息的指针
 * @return 读取到的指令（16 位或 32 位）；若访问触发故障，则故障信息
 *         通过 trap 返回
 *
 * @note 该函数只能在正常上下文中调用。
 */
uint64_t __cpu_vcpu_unpriv_read_insn(uint64_t guest_addr, struct cpu_vcpu_trap *trap);

/**
 * @brief 从客户机内存读取一个机器字
 *
 * @param guest_addr 客户机虚拟地址
 * @param trap 用于返回访问失败时陷入信息的指针
 * @return 读取到的机器字（64 位平台为 64 位，32 位平台为 32 位）；若访问
 *         触发故障，则故障信息通过 trap 返回
 *
 * @note 该函数只能在正常上下文中调用。
 */
uint64_t __cpu_vcpu_unpriv_read_ulong(uint64_t guest_addr, struct cpu_vcpu_trap *trap);

#endif
