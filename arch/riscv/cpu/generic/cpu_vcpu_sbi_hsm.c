/**
 * Copyright (c) 2020 Western Digital Corporation or its affiliates.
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
 * @file cpu_vcpu_sbi_hsm.c
 * @author Anup Patel (anup.patel@wdc.com)
 * @brief SBI v0.2 HSM（HART 状态管理）扩展的实现
 *
 * @details 实现 HSM 扩展中启动、停止、查询状态和挂起 HART 的功能号，
 *          使客户机能够管理其虚拟 HART 的生命周期。
 */

#include <cpu_vcpu_sbi.h>
#include <riscv_sbi.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_macros.h>
#include <vmm_manager.h>
#include <vmm_vcpu_irq.h>

/**
 * @brief 处理 SBI HSM 扩展的 ECALL 请求
 *
 * @param vcpu 发起调用的虚拟 CPU
 * @param ext_id SBI 扩展 ID（当前未使用，固定为 SBI_EXT_HSM）
 * @param func_id HSM 扩展内的功能号
 * @param args 指向 SBI 调用参数的数组
 * @param out 指向 SBI 返回值结构的指针
 * @return 成功返回 0，失败返回相应的 SBI 错误码
 *
 * @details HART_START 校验目标虚拟 CPU 的状态和入口地址后唤醒目标；
 *          HART_STOP 复位当前虚拟 CPU；HART_GET_STATUS 返回目标 HART
 *          的运行状态；HART_SUSPEND 仅支持默认的可恢复挂起方式。
 */
static int vcpu_sbi_hsm_ecall(vmm_vcpu_t *vcpu, uint64_t ext_id, uint64_t func_id, uint64_t *args, struct cpu_vcpu_sbi_return *out)
{
    int               rc;
    uint32_t          reg_flags = 0x0;
    physical_addr_t   outaddr;
    physical_size_t   availsz;
    vmm_vcpu_t       *rvcpu;
    struct vmm_guest *guest = vcpu->guest;

    switch (func_id) {
        case SBI_EXT_HSM_HART_START:
            rvcpu = vmm_manager_guest_vcpu(guest, args[0]);

            if (!rvcpu || (rvcpu == vcpu) || (vmm_manager_vcpu_get_state(rvcpu) != VMM_VCPU_STATE_RESET)) {
                return SBI_ERR_INVALID_PARAM;
            }

            rc = vmm_guest_physical_map(guest, args[1], 1, &outaddr, &availsz, &reg_flags);

            if (rc || !(reg_flags & (VMM_REGION_IS_RAM | VMM_REGION_IS_ROM))) {
                return SBI_ERR_INVALID_ADDRESS;
            }

            riscv_regs(rvcpu)->sepc = args[1];
            riscv_regs(rvcpu)->a0   = rvcpu->subid;
            riscv_regs(rvcpu)->a1   = args[2];

            if (vmm_manager_vcpu_kick(rvcpu) != 0) {
                return SBI_ERR_FAILED;
            }

            break;

        case SBI_EXT_HSM_HART_STOP:
            if (vmm_manager_vcpu_reset(vcpu) != 0) {
                return SBI_ERR_FAILED;
            }

            break;

        case SBI_EXT_HSM_HART_GET_STATUS:
            rvcpu = vmm_manager_guest_vcpu(guest, args[0]);

            if (!rvcpu) {
                return SBI_ERR_INVALID_PARAM;
            }

            if (vmm_manager_vcpu_get_state(rvcpu) != VMM_VCPU_STATE_RESET) {
                out->value = SBI_HSM_STATE_STARTED;
            } else {
                out->value = SBI_HSM_STATE_STOPPED;
            }

            break;

        case SBI_EXT_HSM_HART_SUSPEND:
            if (args[0] == SBI_HSM_SUSPEND_RET_DEFAULT) {
                /* 使用默认超时时间等待中断 */
                vmm_vcpu_irq_wait_timeout(vcpu, 0);
            } else if (
                (args[0] == SBI_HSM_SUSPEND_NON_RET_DEFAULT) || (SBI_HSM_SUSPEND_RET_PLATFORM <= args[0] && args[0] <= SBI_HSM_SUSPEND_RET_LAST) ||
                (SBI_HSM_SUSPEND_NON_RET_PLATFORM <= args[0] && args[0] <= SBI_HSM_SUSPEND_NON_RET_LAST)) {
                return SBI_ERR_NOT_SUPPORTED;
            } else {
                return SBI_ERR_INVALID_PARAM;
            }

            break;

        default:
            return SBI_ERR_NOT_SUPPORTED;
    }

    return 0;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










const struct cpu_vcpu_sbi_extension vcpu_sbi_hsm = {
    .name        = "hsm",
    .extid_start = SBI_EXT_HSM,
    .extid_end   = SBI_EXT_HSM,
    .handle      = vcpu_sbi_hsm_ecall,
};
