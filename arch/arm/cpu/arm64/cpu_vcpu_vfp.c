/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file cpu_vcpu_vfp.c
 * @author Anup Patel (anup@brainfault.org)
 * @author Sting Cheng (sting.cheng@gmail.com)
 * @brief Source file for VCPU VFP emulation
 */

#include <arch_regs.h>
#include <cpu_inline_asm.h>
#include <cpu_vcpu_switch.h>
#include <cpu_vcpu_vfp.h>
#include <vmm_error.h>
#include <vmm_stdio.h>

#include <arm_features.h>

/**
 * @brief 保存虚拟 CPU 的 VFP 上下文
 *
 * @param vcpu 待保存浮点上下文的虚拟 CPU
 *
 * @details 虚拟 CPU 不具备 VFPv3 特性时直接返回；否则调用低层
 *          cpu_vcpu_vfp_regs_save()，把 FPEXC32_EL2、FPCR、FPSR 以及
 *          Q0-Q31（共 32 个 128 位寄存器，存入 fpregs[64] 的两两 64 位
 *          槽位）保存到该虚拟 CPU 私有区。与 arm32ve 不同，这里不做
 *          陷入位判断，也不关闭宿主 FPU，每次切换-out 都完整保存。
 */
void cpu_vcpu_vfp_save(vmm_vcpu_t *vcpu)
{
    struct arm_private  *p   = arm_private(vcpu);
    struct arm_priv_vfp *vfp = &p->vfp;

    /* Do nothing if:
     * 1. VCPU does not have VFPv3 feature
     */
    if (!arm_feature(vcpu, ARM_FEATURE_VFP3)) {
        return;
    }

    /* Low-level VFP register save */
    cpu_vcpu_vfp_regs_save(vfp);
}

/**
 * @brief 恢复虚拟 CPU 的 VFP 上下文
 *
 * @param vcpu 待恢复浮点上下文的虚拟 CPU
 *
 * @details 虚拟 CPU 不具备 VFPv3 特性时直接返回；否则调用低层
 *          cpu_vcpu_vfp_regs_restore()，把该虚拟 CPU 私有区中的 Q0-Q31
 *          载入当前 CPU 的浮点寄存器，再依次回写 FPSR、FPCR 与
 *          FPEXC32_EL2，随后由 eret 进入客户机。
 */
void cpu_vcpu_vfp_restore(vmm_vcpu_t *vcpu)
{
    struct arm_private  *p   = arm_private(vcpu);
    struct arm_priv_vfp *vfp = &p->vfp;

    /* Do nothing if:
     * 1. VCPU does not have VFPv3 feature
     */
    if (!arm_feature(vcpu, ARM_FEATURE_VFP3)) {
        return;
    }

    /* Low-level VFP register restore */
    cpu_vcpu_vfp_regs_restore(vfp);
}

/**
 * @brief 处理虚拟 CPU 的 VFP/Advanced SIMD 陷入
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（当前未实现，未使用）
 * @param regs 陷入时的架构寄存器集合（当前未实现，未使用）
 * @param il 陷入指令长度（ESR 的 IL 位，当前未实现，未使用）
 * @param iss 陷入指令的具体综合征（ESR 的 ISS 字段，当前未实现，未使用）
 *
 * @return 当前未实现，固定返回 VMM_ERR_FAIL
 *
 * @details TODO：后续实现。由 cpu_vcpu_emulate_simd_fp_regs() 等 Aarch64
 *          SIMD/浮点陷入模拟函数转交调用，返回失败后上层不会推进 PC，
 *          客户机的浮点访问目前无法被模拟。
 */
int cpu_vcpu_vfp_trap(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    /* For now we don't handle VFP trap so just return failure. */
    return VMM_ERR_FAIL;
}

/**
 * @brief 打印虚拟 CPU 的 VFP 上下文
 *
 * @param cdev 用于输出的字符设备
 * @param vcpu 待打印浮点上下文的虚拟 CPU
 *
 * @details 虚拟 CPU 不具备 VFPv3 特性时直接返回；否则依次打印 VFP 特性寄存器
 *          （MVFR0_EL1/MVFR1_EL1/MVFR2_EL1）、系统寄存器（FPCR/FPSR/
 *          FPEXC32_EL2）以及浮点数据寄存器。数据寄存器部分按 fpregs[64]
 *          的 64 个槽位逐项输出（标签为 D00-D63，每行两个），而数组实际
 *          保存的是 32 个 128 位 V 寄存器，即每个 V 寄存器占相邻两项。
 */
void cpu_vcpu_vfp_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    uint32_t             i;
    struct arm_priv_vfp *vfp = &arm_private(vcpu)->vfp;

    /* Do nothing if:
     * 1. VCPU does not have VFPv3 feature
     */
    if (!arm_feature(vcpu, ARM_FEATURE_VFP3)) {
        return;
    }

    vmm_cdev_printf(cdev, "VFP Feature Registers\n");
    vmm_cdev_printf(cdev, " %11s=0x%08" PRIx32 "         %11s=0x%08" PRIx32 "\n", "MVFR0_EL1", vfp->mvfr0, "MVFR1_EL1", vfp->mvfr1);
    vmm_cdev_printf(cdev, " %11s=0x%08" PRIx32 "\n", "MVFR2_EL1", vfp->mvfr2);
    vmm_cdev_printf(cdev, "VFP System Registers\n");
    vmm_cdev_printf(cdev, " %11s=0x%08" PRIx32 "         %11s=0x%08" PRIx32 "\n", "FPCR", vfp->fpcr, "FPSR", vfp->fpsr);
    vmm_cdev_printf(cdev, " %11s=0x%08" PRIx32 "\n", "FPEXC32_EL2", vfp->fpexc32);
    vmm_cdev_printf(cdev, "VFP Data Registers");

    for (i = 0; i < 64; i++) {
        if (i % 2 == 0) {
            vmm_cdev_printf(cdev, "\n");
        }

        vmm_cdev_printf(cdev, " %9s%02d=0x%016" PRIx64, "D", (i), vfp->fpregs[i]);
    }

    vmm_cdev_printf(cdev, "\n");
}

/**
 * @brief 初始化虚拟 CPU 的 VFP 上下文
 *
 * @param vcpu 待初始化浮点上下文的虚拟 CPU
 *
 * @return 固定返回 VMM_OK（宿主或虚拟 CPU 不支持浮点时清零特性标志后同样返回 VMM_OK）
 *
 * @details 先清零 VFP 上下文。若宿主 CPU 无 FPU（软件浮点），或虚拟 CPU 不具备
 *          VFPv3 特性，则跳转到 no_vfp_for_vcpu 分支：保持 CPTR 中的 TFP 陷入位
 *          （由 arch_vcpu_init() 在本函数之前默认置位）不放开浮点访问，并清除该虚拟 CPU
 *          的 MVFR/VFP/VFPv3/VFP4 特性标志，使其浮点访问一律产生未定义指令异常；
 *          否则清除 CPTR 的 TFP 位放开浮点访问，并把宿主的 MVFR0_EL1、
 *          MVFR1_EL1、MVFR2_EL1 原样读入上下文，使客户机看到与宿主一致的
 *          浮点能力。
 */
int cpu_vcpu_vfp_init(vmm_vcpu_t *vcpu)
{
    struct arm_private  *p   = arm_private(vcpu);
    struct arm_priv_vfp *vfp = &arm_private(vcpu)->vfp;

    /* Clear VCPU VFP context */
    memset(vfp, 0, sizeof(struct arm_priv_vfp));

    /* If host HW does not have VFP (i.e. software VFP) then
     * clear all VFP feature flags so that VCPU always gets
     * undefined exception when accessing VFP registers.
     */
    if (!cpu_supports_fpu()) {
        goto no_vfp_for_vcpu;
    }

    /* If Host HW does not support VFPv3 or higher then
     * don't allow VFP access to VCPU using CPTR_EL2
     */
    if (arm_feature(vcpu, ARM_FEATURE_VFP3)) {
        p->cptr &= ~CPTR_TFP_MASK;
    } else {
        goto no_vfp_for_vcpu;
    }

    /* Current strategy is to show VFP feature registers
     * same as underlying Host HW so that Guest sees same
     * VFP capabilities as Host HW.
     */
    vfp->mvfr0 = mrs(mvfr0_el1);
    vfp->mvfr1 = mrs(mvfr1_el1);
    vfp->mvfr2 = mrs(mvfr2_el1);

    return VMM_OK;

no_vfp_for_vcpu:
    arm_clear_feature(vcpu, ARM_FEATURE_MVFR);
    arm_clear_feature(vcpu, ARM_FEATURE_VFP);
    arm_clear_feature(vcpu, ARM_FEATURE_VFP3);
    arm_clear_feature(vcpu, ARM_FEATURE_VFP4);
    return VMM_OK;
}

/**
 * @brief 反初始化虚拟 CPU 的 VFP 上下文
 *
 * @param vcpu 待去初始化浮点上下文的虚拟 CPU（当前未实现，未使用）
 *
 * @return 固定返回 VMM_OK
 *
 * @details VFP 上下文内嵌在虚拟 CPU 私有区中，无需释放资源，当前无实际工作。
 */
int cpu_vcpu_vfp_deinit(vmm_vcpu_t *vcpu)
{
    /* For now nothing to do here. */
    return VMM_OK;
}
