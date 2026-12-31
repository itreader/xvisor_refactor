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
 * @file cpu_vcpu_ptrauth.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Source file for VCPU Pointer Authentication
 */

#include <arch_regs.h>
#include <cpu_inline_asm.h>
#include <cpu_vcpu_ptrauth.h>
#include <cpu_vcpu_switch.h>
#include <vmm_error.h>
#include <vmm_stdio.h>

#include <arm_features.h>

/**
 * @brief 保存指定虚拟 CPU 的指针认证（PTRAUTH）上下文
 *
 * @param vcpu 目标虚拟 CPU，其私有数据中的 ptrauth 区域用于接收密钥值
 *
 * @details 未开启 ARM_FEATURE_PTRAUTH 特性时直接返回；否则调用汇编例程
 *          cpu_vcpu_ptrauth_regs_save()，把当前硬件上的 APIA/APIB/APDA/
 *          APDB/APGA KEYLO_EL1 与 KEYHI_EL1 共十个密钥寄存器读入 vcpu
 *          私有上下文。在 VCPU 被换出（抢占）时调用。
 */
void cpu_vcpu_ptrauth_save(vmm_vcpu_t *vcpu)
{
    struct arm_priv_ptrauth *ptrauth = &arm_private(vcpu)->ptrauth;

    if (!arm_feature(vcpu, ARM_FEATURE_PTRAUTH)) {
        return;
    }

    /* Low-level PTRAUTH register save */
    cpu_vcpu_ptrauth_regs_save(ptrauth);
}

/**
 * @brief 恢复指定虚拟 CPU 的指针认证（PTRAUTH）上下文
 *
 * @param vcpu 目标虚拟 CPU，从其私有数据中的 ptrauth 区域取回密钥值
 *
 * @details 未开启 ARM_FEATURE_PTRAUTH 特性时直接返回；否则调用汇编例程
 *          cpu_vcpu_ptrauth_regs_restore()，把 vcpu 私有上下文中保存的
 *          十个密钥值写回硬件寄存器。在 VCPU 即将切入运行时调用。
 */
void cpu_vcpu_ptrauth_restore(vmm_vcpu_t *vcpu)
{
    struct arm_priv_ptrauth *ptrauth = &arm_private(vcpu)->ptrauth;

    if (!arm_feature(vcpu, ARM_FEATURE_PTRAUTH)) {
        return;
    }

    /* Low-level PTRAUTH register restore */
    cpu_vcpu_ptrauth_regs_restore(ptrauth);
}

/**
 * @brief 打印指定虚拟 CPU 的指针认证（PTRAUTH）上下文
 *
 * @param cdev 输出寄存器表格的字符设备（终端）
 * @param vcpu 目标虚拟 CPU，读取其私有数据中的 ptrauth 区域
 *
 * @details 未开启 ARM_FEATURE_PTRAUTH 特性时直接返回，不输出任何内容。
 *          打印的是 vcpu 私有上下文中缓存的五组 EL1 密钥（APIA、APIB、
 *          APDA、APDB、APGA 的 KEYLO/KEYHI），而非直接读取硬件寄存器，
 *          因此需先保存上下文才能得到最新值。
 */
void cpu_vcpu_ptrauth_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    struct arm_priv_ptrauth *ptrauth = &arm_private(vcpu)->ptrauth;

    if (!arm_feature(vcpu, ARM_FEATURE_PTRAUTH)) {
        return;
    }

    vmm_cdev_printf(cdev, "Pointer Authentication EL1 Registers\n");
    vmm_cdev_printf(
        cdev, " %13s=0x%016" PRIx64 " %13s=0x%016" PRIx64 "\n", "APIAKEYLO_EL1", ptrauth->apiakeylo_el1, "APIAKEYHI_EL1", ptrauth->apiakeyhi_el1);
    vmm_cdev_printf(
        cdev, " %13s=0x%016" PRIx64 " %13s=0x%016" PRIx64 "\n", "APIBKEYLO_EL1", ptrauth->apibkeylo_el1, "APIBKEYHI_EL1", ptrauth->apibkeyhi_el1);
    vmm_cdev_printf(
        cdev, " %13s=0x%016" PRIx64 " %13s=0x%016" PRIx64 "\n", "APDAKEYLO_EL1", ptrauth->apdakeylo_el1, "APDAKEYHI_EL1", ptrauth->apdakeyhi_el1);
    vmm_cdev_printf(
        cdev, " %13s=0x%016" PRIx64 " %13s=0x%016" PRIx64 "\n", "APDBKEYLO_EL1", ptrauth->apdbkeylo_el1, "APDBKEYHI_EL1", ptrauth->apdbkeyhi_el1);
    vmm_cdev_printf(
        cdev, " %13s=0x%016" PRIx64 " %13s=0x%016" PRIx64 "\n", "APGAKEYLO_EL1", ptrauth->apgakeylo_el1, "APGAKEYHI_EL1", ptrauth->apgakeyhi_el1);
}

/**
 * @brief 初始化指定虚拟 CPU 的指针认证（PTRAUTH）上下文
 *
 * @param vcpu 目标虚拟 CPU，清零其私有 ptrauth 区域并按需修改其 HCR 值
 * @return 固定返回 VMM_OK（宿主不支持时仅清除特性位，不作为错误返回）
 *
 * @details 先无条件清零 vcpu 的 ptrauth 上下文；若该 VCPU 未开启
 *          ARM_FEATURE_PTRAUTH 特性则直接结束。随后读取
 *          ID_AA64ISAR1_EL1 的 APA（架构算法）与 API（实现自定义算法）
 *          字段，两者都为 0 说明宿主硬件不支持地址认证，此时清除该
 *          VCPU 的 ARM_FEATURE_PTRAUTH 特性并结束；否则在 vcpu 的 HCR
 *          中置起 HCR_APL 与 HCR_APK 位，放开客户机对指针认证算法与
 *          密钥寄存器的访问。
 */
int cpu_vcpu_ptrauth_init(vmm_vcpu_t *vcpu)
{
    struct arm_priv_ptrauth *ptrauth = &arm_private(vcpu)->ptrauth;

    /* Clear VCPU PTRAUTH context */
    memset(ptrauth, 0, sizeof(struct arm_priv_ptrauth));

    if (!arm_feature(vcpu, ARM_FEATURE_PTRAUTH)) {
        goto done;
    }

    if (!cpu_supports_address_auth_arch() && !cpu_supports_address_auth_imp()) {
        arm_clear_feature(vcpu, ARM_FEATURE_PTRAUTH);
        goto done;
    }

    arm_private(vcpu)->hcr |= (HCR_APL_MASK | HCR_APK_MASK);

done:
    return VMM_OK;
}

/**
 * @brief 反初始化指定虚拟 CPU 的指针认证（PTRAUTH）上下文
 *
 * @param vcpu 目标虚拟 CPU（当前未使用）
 * @return 固定返回 VMM_OK
 *
 * @details ptrauth 上下文随 vcpu 私有数据一并释放，目前无需额外清理。
 */
int cpu_vcpu_ptrauth_deinit(vmm_vcpu_t *vcpu)
{
    /* For now nothing to do here. */
    return VMM_OK;
}
