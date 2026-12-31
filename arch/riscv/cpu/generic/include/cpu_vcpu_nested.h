/**
 * Copyright (c) 2022 Ventana Micro Systems Inc.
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
 * @file cpu_vcpu_nested.h
 * @author Anup Patel (apatel@ventanamicro.com)
 * @brief VCPU 嵌套虚拟化支持接口
 *
 * @details 提供虚拟 HS 模式下的嵌套 CSR 访问、NACL 共享内存同步、
 *          HFENCE、HLV/HSV 指令模拟以及虚拟 VS 模式中断注入等接口。
 */

#ifndef _CPU_VCPU_NESTED_H__
#define _CPU_VCPU_NESTED_H__

#include <arch_regs.h>
#include <vmm_types.h>

struct vmm_vcpu;
struct cpu_vcpu_trap;
struct arch_regs;
struct vmm_char_device;
typedef struct vmm_vcpu        vmm_vcpu_t;
typedef struct vmm_char_device vmm_char_device_t;

/**
 * @brief 刷新嵌套软件 TLB
 *
 * @param vcpu 目标虚拟 CPU
 * @param guest_gpa 客户机物理地址范围的起始值
 * @param guest_gpa_size 客户机物理地址范围的大小
 *
 * @details 当 guest_gpa 与 guest_gpa_size 均为 0 时刷新全部表项，
 *          否则只刷新与指定范围重叠的表项。
 */
void cpu_vcpu_nested_software_tlb_flush(vmm_vcpu_t *vcpu, physical_addr_t guest_gpa, physical_size_t guest_gpa_size);

/**
 * @brief 初始化嵌套虚拟化状态
 *
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx 错误码
 */
int cpu_vcpu_nested_init(vmm_vcpu_t *vcpu);

/**
 * @brief 复位嵌套虚拟化状态
 *
 * @param vcpu 目标虚拟 CPU
 */
void cpu_vcpu_nested_reset(vmm_vcpu_t *vcpu);

/**
 * @brief 释放嵌套虚拟化状态
 *
 * @param vcpu 目标虚拟 CPU
 */
void cpu_vcpu_nested_deinit(vmm_vcpu_t *vcpu);

/**
 * @brief 转储嵌套虚拟化相关寄存器
 *
 * @param cdev 用于输出的字符设备
 * @param vcpu 目标虚拟 CPU
 */
void cpu_vcpu_nested_dump_regs(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu);

/**
 * @brief 读改写嵌套的非虚拟化 S 模式 CSR
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param csr_num CSR 编号
 * @param val 用于返回 CSR 读值的指针
 * @param new_val 要写入的新值
 * @param wr_mask 写掩码，标识 new_val 中需要更新的位
 * @return 成功返回 VMM_OK，需要注入陷入时返回 TRAP_RETURN_xxx，失败返回负的错误码
 */
int cpu_vcpu_nested_smode_csr_rmw(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t csr_num, uint64_t *val, uint64_t new_val, uint64_t wr_mask);

/**
 * @brief 读改写嵌套的 H 扩展 CSR
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param csr_num CSR 编号
 * @param val 用于返回 CSR 读值的指针
 * @param new_val 要写入的新值
 * @param wr_mask 写掩码，标识 new_val 中需要更新的位
 * @return 成功返回 VMM_OK，需要注入陷入时返回 TRAP_RETURN_xxx，失败返回负的错误码
 */
int cpu_vcpu_nested_hext_csr_rmw(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t csr_num, uint64_t *val, uint64_t new_val, uint64_t wr_mask);

/**
 * @brief 设置嵌套 CSR 共享内存的地址
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param addr 共享内存的客户机物理地址（-1 表示取消共享内存映射）
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx 错误码
 */
int cpu_vcpu_nested_setup_shmem(vmm_vcpu_t *vcpu, arch_regs_t *regs, physical_addr_t addr);

/**
 * @brief 检查共享内存中嵌套 CSR 值的脏状态
 *
 * @param vcpu 目标虚拟 CPU
 * @param csr_num CSR 编号
 * @return 该 CSR 在共享内存中被标记为脏时返回 true，否则返回 false
 */
bool cpu_vcpu_nested_check_shmem(vmm_vcpu_t *vcpu, uint32_t csr_num);

/**
 * @brief 更新共享内存中的嵌套 CSR 值并清除脏状态
 *
 * @param vcpu 目标虚拟 CPU
 * @param csr_num CSR 编号
 * @param csr_val 要写入共享内存的 CSR 值
 */
void cpu_vcpu_nested_update_shmem(vmm_vcpu_t *vcpu, uint32_t csr_num, uint64_t csr_val);

/**
 * @brief 将共享内存中的嵌套 CSR 同步到 VCPU 状态
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param csr_num 要同步的 CSR 编号（-1UL 表示同步全部）
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx 错误码
 */
int cpu_vcpu_nested_sync_csr(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint64_t csr_num);

/**
 * @brief 执行共享内存中记录的嵌套 HFENCE 请求
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param entry_num 要处理的表项编号（-1UL 表示处理全部）
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx 错误码
 */
int cpu_vcpu_nested_sync_hfence(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint64_t entry_num);

/**
 * @brief 使用共享内存准备 SRET 返回
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 *
 * @details 同步共享内存中的 CSR 与 HFENCE 请求，并恢复共享内存中
 *          保存的通用寄存器。
 */
void cpu_vcpu_nested_prep_sret(vmm_vcpu_t *vcpu, arch_regs_t *regs);

/**
 * @brief 依据共享内存中的标志自动交换 CSR
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 */
void cpu_vcpu_nested_autoswap(vmm_vcpu_t *vcpu, arch_regs_t *regs);

/**
 * @brief 处理嵌套的客户机页故障
 *
 * @param vcpu 目标虚拟 CPU
 * @param trap_from_smode 陷入是否来自虚拟 S 模式
 * @param trap 输入的陷入信息
 * @param out_trap 用于返回需注入虚拟 HS 模式的陷入信息
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx 错误码
 */
int cpu_vcpu_nested_page_fault(vmm_vcpu_t *vcpu, bool trap_from_smode, const struct cpu_vcpu_trap *trap, struct cpu_vcpu_trap *out_trap);

/**
 * @brief 处理嵌套的 hfence.vvma 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param vaddr 要刷新的客户机虚拟地址，NULL 表示不按地址过滤
 * @param asid 要刷新的地址空间 ID，NULL 表示不按 ASID 过滤
 */
void cpu_vcpu_nested_hfence_vvma(vmm_vcpu_t *vcpu, uint64_t *vaddr, uint32_t *asid);

/**
 * @brief 处理嵌套的 hfence.gvma 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param gaddr 要刷新的客户机物理地址，NULL 表示不按地址过滤
 * @param vmid 要刷新的虚拟机 ID，NULL 表示不按 VMID 过滤
 */
void cpu_vcpu_nested_hfence_gvma(vmm_vcpu_t *vcpu, physical_addr_t *gaddr, uint32_t *vmid);

/**
 * @brief 处理嵌套的 hlv 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param vaddr 客户机虚拟地址
 * @param hlvx 是否以 HLVX 方式（按取指权限）读取
 * @param data 读取数据的输出缓冲区
 * @param len 访问长度
 * @param out_scause 用于返回模拟异常的 cause
 * @param out_stval 用于返回模拟异常的 stval
 * @param out_htval 用于返回模拟异常的 htval
 * @return 成功返回 VMM_OK，失败返回负的错误码
 */
int cpu_vcpu_nested_hlv(
    vmm_vcpu_t *vcpu, uint64_t vaddr, bool hlvx, void *data, uint64_t len, uint64_t *out_scause, uint64_t *out_stval, uint64_t *out_htval);

/**
 * @brief 处理嵌套的 hsv 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param vaddr 客户机虚拟地址
 * @param data 要写入的数据缓冲区
 * @param len 访问长度
 * @param out_scause 用于返回模拟异常的 cause
 * @param out_stval 用于返回模拟异常的 stval
 * @param out_htval 用于返回模拟异常的 htval
 * @return 成功返回 VMM_OK，失败返回负的错误码
 */
int cpu_vcpu_nested_hsv(
    vmm_vcpu_t *vcpu, uint64_t vaddr, const void *data, uint64_t len, uint64_t *out_scause, uint64_t *out_stval, uint64_t *out_htval);

/** @brief 触发嵌套虚拟化状态切换的事件类型 */
enum nested_set_virt_event {
    NESTED_SET_VIRT_EVENT_TRAP = 0, /**< 由陷入触发状态切换 */
    NESTED_SET_VIRT_EVENT_SRET,     /**< 由 SRET 指令触发状态切换 */
};

/**
 * @brief 切换嵌套虚拟化状态
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param event 触发状态切换的事件
 * @param virt 目标嵌套虚拟化状态
 * @param spvp 目标 hstatus.SPVP 值
 * @param gva 目标 hstatus.GVA 值
 *
 * @note 该函数同时会更新客户机 hstatus.SPV、hstatus.SPVP 与 hstatus.GVA 位。
 */
void cpu_vcpu_nested_set_virt(vmm_vcpu_t *vcpu, struct arch_regs *regs, enum nested_set_virt_event event, bool virt, bool spvp, bool gva);

/**
 * @brief 注入虚拟 VS 模式中断
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 */
void cpu_vcpu_nested_take_vsirq(vmm_vcpu_t *vcpu, struct arch_regs *regs);

#endif
