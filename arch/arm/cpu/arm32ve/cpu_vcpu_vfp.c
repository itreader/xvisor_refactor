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
 * @brief Source file for VCPU cp10 and cp11 emulation
 */

#include <arch_regs.h>
#include <arm_features.h>
#include <cpu_inline_asm.h>
#include <cpu_vcpu_inject.h>
#include <cpu_vcpu_switch.h>
#include <cpu_vcpu_vfp.h>
#include <vmm_error.h>
#include <vmm_stdio.h>

/**
 * @brief 保存虚拟 CPU 的 VFP/ASIMD 寄存器
 *
 * @param vcpu 目标虚拟 CPU
 *
 * @details 虚拟 CPU 不具备 VFPv3 特性时直接返回；若当前 HCPTR 中 CP10/CP11
 *          陷阱位均未置位（即 VFP/ASIMD 未被陷入），则把 VFP/ASIMD 寄存器
 *          保存到虚拟 CPU 私有区；最后清除 FPEXC.EN 强制关闭 FPU（
 *          管理程序自身不使用 VFP）。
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

    /* If VFP/ASIMD traps were disabled then:
     * 1. Save VFP/ASIMD regs
     * 2. Enable VFP/ASIMD traps
     */
    if (!(p->hcptr & (HCPTR_TCP11_MASK | HCPTR_TCP10_MASK))) {
        cpu_vcpu_vfp_regs_save(vfp);
    }

    /* Force disable FPU
     * Note: We don't use VFP in hypervisor so
     * better disable it.
     */
    write_fpexc(read_fpexc() & ~FPEXC_EN_MASK);
}

/**
 * @brief 恢复对虚拟 CPU 的 VFP/ASIMD 陷阱拦截
 *
 * @param vcpu 目标虚拟 CPU
 *
 * @details 在私有区 HCPTR 中置位 TASE 与 CP10/CP11，确保后续 VFP/ASIMD
 *          访问被陷入；并置位 FPEXC.EN 强制使能 FPU——若不使能 FPU 则
 *          不会产生 VFP 陷入，无法通过 HCPTR 完成拦截。
 */
void cpu_vcpu_vfp_restore(vmm_vcpu_t *vcpu)
{
    struct arm_private *p = arm_private(vcpu);

    /* Make sure we trap VFP/ASIMD */
    p->hcptr |= (HCPTR_TASE_MASK);
    p->hcptr |= (HCPTR_TCP11_MASK | HCPTR_TCP10_MASK);

    /* Force enable FPU
     * Note: If FPU is not enabled then we don't get
     * VFP traps so we force enable FPU and setup
     * traps using HCPTR register.
     */
    write_fpexc(read_fpexc() | FPEXC_EN_MASK);
}

/**
 * @brief 处理虚拟 CPU 的 VFP/ASIMD 陷入
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 的架构寄存器
 * @param il 陷入指令长度（当前实现未使用）
 * @param iss 陷入综合状态字（当前实现未使用）
 * @param is_asimd 是否为 ASIMD 陷入（当前实现未使用）
 *
 * @details 虚拟 CPU 不具备 VFPv3 特性时注入未定义指令异常代替模拟；
 *          否则清除私有区 HCPTR 的 TASE 与 CP10/CP11 陷阱位并写回 HCPTR
 *          寄存器以关闭 VFP/ASIMD 陷入，再把保存的 VFP/ASIMD 寄存器
 *          恢复到硬件。
 * @return 固定返回 VMM_OK
 */
int cpu_vcpu_vfp_trap(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, bool is_asimd)
{
    struct arm_private  *p   = arm_private(vcpu);
    struct arm_priv_vfp *vfp = &p->vfp;

    /* Inject undefined exception if:
     * 1. VCPU does not have VFPv3 feature
     */
    if (!arm_feature(vcpu, ARM_FEATURE_VFP3)) {
        /* Inject undefined exception */
        cpu_vcpu_inject_undef(vcpu, regs);
        return VMM_OK;
    }

    /* If VFP/ASIMD traps were enabled then:
     * 1. Disable VFP/ASIMD traps
     * 2. Restore VFP/ASIMD regs
     */
    p->hcptr &= ~(HCPTR_TASE_MASK);
    p->hcptr &= ~(HCPTR_TCP11_MASK | HCPTR_TCP10_MASK);
    write_hcptr(p->hcptr);
    cpu_vcpu_vfp_regs_restore(vfp);

    return VMM_OK;
}

/**
 * @brief 打印虚拟 CPU 保存的 VFP 上下文
 *
 * @param cdev 输出使用的字符设备
 * @param vcpu 目标虚拟 CPU
 *
 * @details 虚拟 CPU 不具备 VFPv3 特性时直接返回；否则依次输出 VFP 标识
 *          寄存器（FPSID/MVFR0/MVFR1）、系统寄存器（FPEXC/FPSCR/FPINST/
 *          FPINST2）以及 32 个 64 位数据寄存器（D0-D31，低 16 个来自
 *          fpregs1、高 16 个来自 fpregs2）。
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

    vmm_cdev_printf(cdev, "VFP Identification Registers\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "FPSID", vfp->fpsid, "MVFR0", vfp->mvfr0, "MVFR1", vfp->mvfr1);
    vmm_cdev_printf(cdev, "VFP System Registers\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "FPEXC", vfp->fpexc, "FPSCR", vfp->fpscr, "FPINST", vfp->fpinst);
    vmm_cdev_printf(cdev, " %7s=0x%08x\n", "FPINST2", vfp->fpinst2);
    vmm_cdev_printf(cdev, "VFP Data Registers");

    for (i = 0; i < 32; i++) {
        if (i % 2 == 0) {
            vmm_cdev_printf(cdev, "\n");
        }

        if (i < 16) {
            vmm_cdev_printf(cdev, " %5s%02d=0x%016llx", "D", (i), vfp->fpregs1[i]);
        } else {
            vmm_cdev_printf(cdev, " %5s%02d=0x%016llx", "D", (i), vfp->fpregs2[i - 16]);
        }
    }

    vmm_cdev_printf(cdev, "\n");
}

/**
 * @brief 初始化虚拟 CPU 的 VFP 上下文
 *
 * @param vcpu 目标虚拟 CPU
 *
 * @details 先清零 VFP 私有上下文；若宿主机不支持 FPU，或宿主机 VFP 架构
 *          版本（FPSID.ARCH）不高于 1、或虚拟 CPU 无 VFPv3 特性，则清除
 *          MVFR/VFP/VFP3/VFP4 特性标志，使虚拟 CPU 访问 VFP 寄存器时
 *          始终收到未定义指令异常；否则按宿主机硬件填充 FPSID、MVFR0、
 *          MVFR1，让客户看到与宿主机一致的 VFP 能力。
 * @return 固定返回 VMM_OK
 */
int cpu_vcpu_vfp_init(vmm_vcpu_t *vcpu)
{
    uint32_t             fpu;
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
     * clear all VFP feature flags so that VCPU always gets
     * undefined exception when accessing VFP registers.
     */
    fpu = (read_fpsid() & FPSID_ARCH_MASK) >> FPSID_ARCH_SHIFT;

    if ((fpu <= 1) || !arm_feature(vcpu, ARM_FEATURE_VFP3)) {
        goto no_vfp_for_vcpu;
    }

    /* Current strategy is to show VFP identification registers
     * same as underlying Host HW so that Guest sees same VFP
     * capabilities as Host HW.
     */
    vfp->fpsid = read_fpsid();
    vfp->mvfr0 = read_mvfr0();
    vfp->mvfr1 = read_mvfr1();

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
 * @param vcpu 目标虚拟 CPU（当前实现未使用）
 *
 * @details 当前实现为空操作，直接返回成功。
 * @return 固定返回 VMM_OK
 */
int cpu_vcpu_vfp_deinit(vmm_vcpu_t *vcpu)
{
    /* For now nothing to do here. */
    return VMM_OK;
}
