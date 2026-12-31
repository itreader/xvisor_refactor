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
 * @file cpu_vcpu_sbi.h
 * @author Atish Patra (atish.patra@wdc.com)
 * @brief 客户机 SBI 调用处理接口
 *
 * @details 定义虚拟 SBI 扩展的描述结构、ECALL 返回值，以及扩展查找、
 *          ECALL 分发、VCPU 级 SBI 状态初始化和错误码转换接口。
 */
#ifndef _CPU_VCPU_SBI_H__
#define _CPU_VCPU_SBI_H__

#include <arch_regs.h>
#include <vmm_types.h>

struct vmm_vcpu;
struct cpu_vcpu_trap;
typedef struct vmm_vcpu vmm_vcpu_t;

/** @name 虚拟 SBI 实现的版本标识
 * @{
 */
#define CPU_VCPU_SBI_VERSION_MAJOR 2 /**< 向客户机报告的 SBI 规范主版本号 */
#define CPU_VCPU_SBI_VERSION_MINOR 0 /**< 向客户机报告的 SBI 规范次版本号 */
#define CPU_VCPU_SBI_IMPID         2 /**< 向客户机报告的 SBI 实现 ID */

/** @} */

/**
 * @brief 虚拟 SBI 调用的返回结果
 */
struct cpu_vcpu_sbi_return {
    uint64_t              value;        /**< 返回给客户机的 SBI 调用值 */
    struct cpu_vcpu_trap *trap;         /**< 需注入虚拟 HS 模式的陷入信息 */
    bool                  regs_updated; /**< 处理函数是否已自行更新客户机寄存器 */
};

/**
 * @brief 虚拟 SBI 扩展的描述信息
 */
struct cpu_vcpu_sbi_extension {
    const char name[16];    /**< 扩展名称，用于设备树禁用属性与调试输出 */
    uint64_t   extid_start; /**< 扩展支持的起始 ID（含） */
    uint64_t   extid_end;   /**< 扩展支持的结束 ID（含） */
    /**
     * @brief 扩展的 ECALL 处理回调
     *
     * 参数依次为目标虚拟 CPU、扩展 ID、功能号、调用参数数组和返回值
     * 结构指针；成功返回 0，失败返回 SBI 规范错误码。
     */
    int (*handle)(vmm_vcpu_t *vcpu, uint64_t ext_id, uint64_t func_id, uint64_t *args, struct cpu_vcpu_sbi_return *out);
    /**
     * @brief 扩展的探测回调
     *
     * 参数为目标虚拟 CPU；返回非 0 表示该扩展对此 VCPU 可用，
     * 返回 0 表示不可用。
     */
    uint64_t (*probe)(vmm_vcpu_t *vcpu);
};

/**
 * @brief 查找与扩展 ID 匹配的虚拟 SBI 扩展
 *
 * @param vcpu 目标虚拟 CPU
 * @param ext_id 扩展 ID
 * @return 找到时返回扩展描述指针，否则返回 NULL
 */
const struct cpu_vcpu_sbi_extension *cpu_vcpu_sbi_find_extension(vmm_vcpu_t *vcpu, uint64_t ext_id);

/**
 * @brief 处理客户机发起的 SBI ECALL
 *
 * @param vcpu 发起调用的虚拟 CPU
 * @param mcause 触发本次调用的陷入 cause
 * @param regs 当前的架构寄存器集合
 * @return 成功返回 0，失败返回 VMM_ERR_xxx 错误码
 */
int cpu_vcpu_sbi_ecall(vmm_vcpu_t *vcpu, ulong mcause, arch_regs_t *regs);

/**
 * @brief 初始化 VCPU 的 SBI 扩展表
 *
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 0，失败返回 VMM_ERR_NOMEM
 */
int cpu_vcpu_sbi_init(vmm_vcpu_t *vcpu);

/**
 * @brief 释放 VCPU 的 SBI 扩展表
 *
 * @param vcpu 目标虚拟 CPU
 */
void cpu_vcpu_sbi_deinit(vmm_vcpu_t *vcpu);

/**
 * @brief 将 Xvisor 错误码转换为 SBI 规范错误码
 *
 * @param xvisor_error Xvisor 错误码
 * @return 对应的 SBI 规范错误码
 */
int cpu_vcpu_sbi_xlate_error(int xvisor_error);

#endif
