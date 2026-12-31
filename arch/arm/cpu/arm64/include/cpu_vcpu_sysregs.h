/**
 * Copyright (c) 2012 Sukanto Ghosh.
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
 * @file cpu_vcpu_sysregs.h
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief Header file for VCPU sysreg, cp15 and cp14 emulation
 */
#ifndef _CPU_VCPU_SYSREGS_H__
#define _CPU_VCPU_SYSREGS_H__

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
 * @return 成功模拟返回 TRUE；寄存器未实现返回 FALSE 并打印 mrc 指令提示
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
 * @param[in] data  要写入寄存器的值，按 set/way 缓存操作时作为操作数
 *
 * @return 成功模拟返回 TRUE；寄存器未实现返回 FALSE 并打印 mcr 指令提示
 *
 * @note 对 DCCISW/DCCSW 会标记其它宿主 CPU 需要刷新数据缓存
 */
bool cpu_vcpu_cp15_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRn, uint32_t CRm, uint32_t data);

/**
 * @brief 读取一个 CP14 协处理器（调试、跟踪、ThumbEE）寄存器
 *
 * @param[in] vcpu  发生本次 CP14 访问的 VCPU
 * @param[in] regs  VCPU 的通用寄存器上下文（本函数未使用）
 * @param[in] opc1  CP14 指令编码中的 op1 字段，用于区分调试/跟踪/ThumbEE 组
 * @param[in] opc2  CP14 指令编码中的 op2 字段
 * @param[in] CRn   CP14 指令编码中的 CRn 字段（寄存器编号）
 * @param[in] CRm   CP14 指令编码中的 CRm 字段
 * @param[out] data 读出的寄存器值，进入函数时先清零，未命中时保持 0
 *
 * @return 成功模拟返回 TRUE；寄存器未实现或 VCPU 无 ThumbEE 特性返回 FALSE
 *
 * @note 目前仅实现 ThumbEE 的 TEECR/TEEHBR，且读取时会同步到 VCPU 私有 sysreg 结构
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
 * @note 目前仅实现 ThumbEE 的 TEECR/TEEHBR，写入硬件后同步更新私有 sysreg 结构
 */
bool cpu_vcpu_cp14_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRn, uint32_t CRm, uint32_t data);

/**
 * @brief 读取一个 AArch64 系统寄存器（MRS 指令模拟）
 *
 * @param[in] vcpu       发生本次 MSR/MRS 陷入的 VCPU
 * @param[in] regs       VCPU 的通用寄存器上下文，未实现时用于打印陷入 PC
 * @param[in] iss_sysreg 异常综合征（ESR.ISS）中给出的系统寄存器编码
 * @param[out] data      读出的 64 位寄存器值，进入函数时先清零，未命中时保持 0
 *
 * @return 成功模拟返回 TRUE；寄存器未实现返回 FALSE 并打印 mrs 提示
 *
 * @note ICC_SRE_EL1 按 RAZ/WI 模拟，以兼容强制启用 GICv3 系统寄存器的客户机
 */
bool cpu_vcpu_sysregs_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t iss_sysreg, uint64_t *data);

/**
 * @brief 写入一个 AArch64 系统寄存器（MSR 指令模拟）
 *
 * @param[in] vcpu       发生本次 MSR/MRS 陷入的 VCPU
 * @param[in] regs       VCPU 的通用寄存器上下文，未实现时用于打印陷入 PC
 * @param[in] iss_sysreg 异常综合征（ESR.ISS）中给出的系统寄存器编码
 * @param[in] data       要写入的 64 位寄存器值，按 set/way 缓存操作时作为操作数
 *
 * @return 成功模拟返回 TRUE；寄存器未实现返回 FALSE 并打印 msr 提示
 *
 * @note DCISW 按 HCR.SWIO 升级为 DCCISW 执行，set/way 类操作会标记其它宿主 CPU
 *       需要刷新数据缓存
 */
bool cpu_vcpu_sysregs_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t iss_sysreg, uint64_t data);

/**
 * @brief 保存 VCPU 的系统寄存器上下文
 *
 * @param[in] vcpu 需要保存上下文的 VCPU
 *
 * @note 由汇编例程把硬件系统寄存器读入 VCPU 私有 sysreg 结构
 */
void cpu_vcpu_sysregs_save(vmm_vcpu_t *vcpu);

/**
 * @brief 恢复 VCPU 的系统寄存器上下文
 *
 * @param[in] vcpu 需要恢复上下文的 VCPU
 *
 * @note 若该 VCPU 曾在其它宿主 CPU 上执行过 set/way 缓存操作，
 *       恢复后会清除本 CPU 的标记并刷新整个数据缓存
 */
void cpu_vcpu_sysregs_restore(vmm_vcpu_t *vcpu);

/**
 * @brief 打印 VCPU 的系统寄存器上下文
 *
 * @param[in] cdev 输出使用的字符设备
 * @param[in] vcpu 需要打印上下文的 VCPU
 *
 * @note 仅在 VCPU 具备 ThumbEE 特性时追加打印 TEECR32_EL1/TEEHBR32_EL1
 */
void cpu_vcpu_sysregs_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu);

/**
 * @brief 初始化 VCPU 的系统寄存器上下文
 *
 * @param[in] vcpu   需要初始化的 VCPU
 * @param[in] cpuid  VCPU 模拟的处理器 ID（MIDR 值），决定 MIDR/MPIDR 的初始化方式
 *
 * @return 始终返回 VMM_OK
 *
 * @note 会先清零整个 sysreg 结构；宿主不支持 ThumbEE 时清除 VCPU 的 ThumbEE 特性，
 *       使其访问相关寄存器时产生未定义指令异常
 */
int cpu_vcpu_sysregs_init(vmm_vcpu_t *vcpu, uint32_t cpuid);

/**
 * @brief 反初始化 VCPU 的系统寄存器上下文
 *
 * @param[in] vcpu 需要反初始化的 VCPU（当前未使用）
 *
 * @return 始终返回 VMM_OK（目前无需释放的资源）
 */
int cpu_vcpu_sysregs_deinit(vmm_vcpu_t *vcpu);

#endif /* _CPU_VCPU_SYSREGS_H__ */
