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
 * @file cpu_vcpu_sbi_xvisor.c
 * @author Anup Patel (apatel@ventanamicro.com)
 * @brief SBI Xvisor 厂商扩展的实现
 *
 * @details 实现 Xvisor 私有的 SBI 扩展（扩展 ID 位于固件扩展区间），
 *          目前仅提供查询虚拟 CPU 是否支持指定 ISA 扩展的功能。
 */

#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_macros.h>
#include <vmm_manager.h>

#include <cpu_hwcap.h>
#include <cpu_vcpu_sbi.h>
#include <riscv_sbi.h>

/** @brief Xvisor 私有 SBI 扩展的扩展 ID */
#define SBI_EXT_XVISOR         (SBI_EXT_FIRMWARE_START + CPU_VCPU_SBI_IMPID)

/** @brief 查询虚拟 CPU 是否支持指定 ISA 扩展的功能号 */
#define SBI_EXT_XVISOR_ISA_EXT 0x0

/**
 * @brief 处理 SBI Xvisor 扩展的 ECALL 请求
 *
 * @param vcpu 发起调用的虚拟 CPU
 * @param ext_id SBI 扩展 ID（当前未使用）
 * @param func_id Xvisor 扩展内的功能号
 * @param args 指向 SBI 调用参数的数组，args[0] 为 ISA 扩展的逻辑 ID
 * @param out 指向 SBI 返回值结构的指针，返回值为扩展可用性
 * @return 成功返回 0，功能号不受支持或参数非法时返回相应的 SBI 错误码
 */
static int vcpu_sbi_xvisor_ecall(vmm_vcpu_t *vcpu, uint64_t ext_id, uint64_t func_id, uint64_t *args, struct cpu_vcpu_sbi_return *out)
{
    switch (func_id) {
        case SBI_EXT_XVISOR_ISA_EXT:
            if (args[0] < RISCV_ISA_EXT_MAX) {
                out->value = __riscv_isa_extension_available(riscv_private(vcpu)->isa, args[0]);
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










const struct cpu_vcpu_sbi_extension vcpu_sbi_xvisor = {
    .name        = "xvisor",
    .extid_start = SBI_EXT_XVISOR,
    .extid_end   = SBI_EXT_XVISOR,
    .handle      = vcpu_sbi_xvisor_ecall,
};
