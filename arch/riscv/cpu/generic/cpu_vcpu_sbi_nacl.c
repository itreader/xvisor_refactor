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
 * @file cpu_vcpu_sbi_nacl.c
 * @author Anup Patel (apatel@ventanamicro.com)
 * @brief SBI 嵌套加速扩展（NACL）的实现
 *
 * @details 实现 NACL 扩展的功能号，使嵌套虚拟化场景下的客户机监管者
 *          可以通过共享内存批量同步 CSR、执行 HFENCE 以及完成 SRET，
 *          减少逐条指令陷入带来的开销。
 */

#include <vmm_error.h>
#include <vmm_macros.h>
#include <vmm_manager.h>
#include <vmm_scheduler.h>

#include <cpu_hwcap.h>
#include <cpu_vcpu_nested.h>
#include <cpu_vcpu_sbi.h>
#include <cpu_vcpu_trap.h>
#include <riscv_sbi.h>

/**
 * @brief 处理 SBI NACL 扩展的 ECALL 请求
 *
 * @param vcpu 发起调用的虚拟 CPU
 * @param ext_id SBI 扩展 ID（当前未使用，固定为 SBI_EXT_NACL）
 * @param func_id NACL 扩展内的功能号
 * @param args 指向 SBI 调用参数的数组
 * @param out 指向 SBI 返回值结构的指针
 * @return 成功返回 0，功能号不受支持时返回 SBI_ERR_NOT_SUPPORTED
 *
 * @details 支持探测 NACL 特性、设置共享内存、同步 CSR/HFENCE 以及
 *          代客户机完成 SRET；其余功能号一律报告不支持。
 */
static int vcpu_sbi_nacl_ecall(vmm_vcpu_t *vcpu, uint64_t ext_id, uint64_t func_id, uint64_t *args, struct cpu_vcpu_sbi_return *out)
{
    int          ret  = VMM_OK;
    arch_regs_t *regs = vmm_scheduler_irq_regs();

    switch (func_id) {
        case SBI_EXT_NACL_PROBE_FEATURE:
            switch (args[0]) {
                case SBI_NACL_FEAT_SYNC_CSR:
                case SBI_NACL_FEAT_SYNC_HFENCE:
                case SBI_NACL_FEAT_SYNC_SRET:
                case SBI_NACL_FEAT_AUTOSWAP_CSR:
                    out->value = 1;
                    break;
                default:
                    out->value = 0;
                    break;
            }
            break;
        case SBI_EXT_NACL_SET_SHMEM:
            if ((args[0] != -1UL) && (args[1] != 0)) {
                ret = VMM_ERR_RANGE;
                break;
            }
            ret = cpu_vcpu_nested_setup_shmem(vcpu, regs, args[0]);
            break;
        case SBI_EXT_NACL_SYNC_CSR:
            ret = cpu_vcpu_nested_sync_csr(vcpu, regs, args[0]);
            break;
        case SBI_EXT_NACL_SYNC_HFENCE:
            ret = cpu_vcpu_nested_sync_hfence(vcpu, regs, args[0]);
            break;
        case SBI_EXT_NACL_SYNC_SRET:
            cpu_vcpu_nested_prep_sret(vcpu, regs);
            /*
             * 忽略 SRET 的返回值，因为此处满足：
             * 1) 嵌套虚拟化处于关闭状态
             * 2) hstatus.SPVP == 1
             */
            cpu_vcpu_sret_insn(vcpu, regs, 0);
            out->regs_updated = TRUE;
            break;
        default:
            return SBI_ERR_NOT_SUPPORTED;
    }

    return cpu_vcpu_sbi_xlate_error(ret);
}

/**
 * @brief 探测 NACL 扩展对当前虚拟 CPU 是否可用
 *
 * @param vcpu 待探测的虚拟 CPU
 * @return 客户机 ISA 包含 H 扩展时返回 1，否则返回 0
 */
static uint64_t vcpu_sbi_nacl_probe(vmm_vcpu_t *vcpu)
{
    return riscv_isa_extension_available(riscv_private(vcpu)->isa, h) ? 1 : 0;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










const struct cpu_vcpu_sbi_extension vcpu_sbi_nacl = {
    .name        = "nacl",
    .extid_start = SBI_EXT_NACL,
    .extid_end   = SBI_EXT_NACL,
    .handle      = vcpu_sbi_nacl_ecall,
    .probe       = vcpu_sbi_nacl_probe,
};
