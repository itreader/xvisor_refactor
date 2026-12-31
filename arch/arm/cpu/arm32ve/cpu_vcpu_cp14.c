/**
 * Copyright (c) 2011-2013 Sting Cheng.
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
 * @file cpu_vcpu_cp14.c
 * @author Sting Cheng (sting.cheng@gmail.com)
 * @author Anup Patel (anup@brainfault.org)
 * @brief Source file for VCPU cp14 (Debug, Trace, and ThumbEE) emulation
 */

#include <arch_regs.h>
#include <cpu_inline_asm.h>
#include <cpu_vcpu_cp14.h>
#include <vmm_error.h>
#include <vmm_stdio.h>

#include <arm_features.h>

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

/**
 * @brief 读取客户机 CP14 协处理器寄存器（Aarch32 MRC 指令）
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合（本函数未使用）
 * @param opc1 MRC 指令编码中的 opc1 字段，用于区分调试/跟踪/ThumbEE 寄存器组
 * @param opc2 MRC 指令编码中的 opc2 字段
 * @param CRn 主寄存器编号（c0 ~ c15）
 * @param CRm 次寄存器编号（c0 ~ c15）
 * @param data 输出参数，写入读到的寄存器值；寄存器未命中时不修改
 * @return 寄存器已建模并成功读取返回 TRUE，未实现或组合非法返回 FALSE
 *
 * @details 目前仅建模 opc1=6 的 ThumbEE 寄存器组（要求 VCPU 具备
 *          ARM_FEATURE_THUMB2EE 特性）：CRn=0 且 CRm=0、opc2=0 时读取
 *          TEECR，CRn=1 且 CRm=0、opc2=0 时读取 TEEHBR，两者均直接读
 *          取宿主硬件并同步到 VCPU 私有 cp14 上下文。opc1=0（调试）、
 *          opc1=1（跟踪）、opc1=7（Jazelle）均打印不支持提示后返回 FALSE。
 */
bool cpu_vcpu_cp14_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRn, uint32_t CRm, uint32_t *data)
{
    struct arm_priv_cp14 *cp14 = &arm_private(vcpu)->cp14;

    switch (opc1) {
        case 6: /* ThumbEE registers. */
            if (!arm_feature(vcpu, ARM_FEATURE_THUMB2EE)) {
                goto bad_reg;
            }

            switch (CRn) {
                case 0: /* TEECR */
                    if ((CRm == 0) && (opc2 == 0)) {
                        cp14->teecr = read_teecr();
                        *data       = cp14->teecr;
                    } else {
                        goto bad_reg;
                    }

                    DPRINTF("%s: TEECR: vcpu=%s data=0x%08x\n", __func__, vcpu->name, *data);
                    break;

                case 1: /* TEEHBR */
                    if ((CRm == 0) && (opc2 == 0)) {
                        cp14->teehbr = read_teehbr();
                        *data        = cp14->teehbr;
                    } else {
                        goto bad_reg;
                    }

                    DPRINTF("%s: TEEHBR: vcpu=%s data=0x%08x\n", __func__, vcpu->name, *data);
                    break;

                default:
                    goto bad_reg;
            };

            break;

        case 0: /* Debug registers */
            vmm_printf("%s: Debug not supported yet!\n", __func__);
            goto bad_reg;

        case 1: /* Trace registers. */
            vmm_printf("%s: Trace not supported yet!\n", __func__);
            goto bad_reg;

        case 7: /* Jazelle registers. */
            vmm_printf("%s: Jazelle not supported yet!\n", __func__);
            goto bad_reg;

        default:
            goto bad_reg;
    }

    return TRUE;

bad_reg:
    vmm_printf("%s: vcpu=%s opc1=%x opc2=%x CRn=%x CRm=%x (invalid)\n", __func__, vcpu->name, opc1, opc2, CRn, CRm);
    return FALSE;
}

/**
 * @brief 写入客户机 CP14 协处理器寄存器（Aarch32 MCR 指令）
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合（本函数未使用）
 * @param opc1 MCR 指令编码中的 opc1 字段，用于区分调试/跟踪/ThumbEE 寄存器组
 * @param opc2 MCR 指令编码中的 opc2 字段
 * @param CRn 主寄存器编号（c0 ~ c15）
 * @param CRm 次寄存器编号（c0 ~ c15）
 * @param data 要写入寄存器的值
 * @return 寄存器已建模并成功写入返回 TRUE，未实现或组合非法返回 FALSE
 *
 * @details 目前仅建模 opc1=6 的 ThumbEE 寄存器组（要求 VCPU 具备
 *          ARM_FEATURE_THUMB2EE 特性）：CRn=0 且 CRm=0、opc2=0 时写入
 *          TEECR，CRn=1 且 CRm=0、opc2=0 时写入 TEEHBR，两者均直接写
 *          入宿主硬件并同步更新 VCPU 私有 cp14 上下文。opc1=0（调试）、
 *          opc1=1（跟踪）、opc1=7（Jazelle）均打印不支持提示后返回 FALSE。
 */
bool cpu_vcpu_cp14_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRn, uint32_t CRm, uint32_t data)
{
    struct arm_priv_cp14 *cp14 = &arm_private(vcpu)->cp14;

    switch (opc1) {
        case 6: /* ThumbEE registers. */
            if (!arm_feature(vcpu, ARM_FEATURE_THUMB2EE)) {
                goto bad_reg;
            }

            switch (CRn) {
                case 0: /* TEECR */
                    DPRINTF("%s: TEECR: vcpu=%s data=0x%08x\n", __func__, vcpu->name, data);

                    if ((CRm == 0) && (opc2 == 0)) {
                        write_teecr(data);
                        cp14->teecr = data;
                    } else {
                        goto bad_reg;
                    }

                    break;

                case 1: /* TEEHBR */
                    DPRINTF("%s: TEEHBR: vcpu=%s data=0x%08x\n", __func__, vcpu->name, data);

                    if ((CRm == 0) && (opc2 == 0)) {
                        write_teehbr(data);
                        cp14->teehbr = data;
                    } else {
                        goto bad_reg;
                    }

                    break;

                default:
                    goto bad_reg;
            };

            break;

        case 0: /* Debug registers */
            vmm_printf("%s: Debug not supported yet!\n", __func__);
            goto bad_reg;

        case 1: /* Trace registers. */
            vmm_printf("%s: Trace not supported yet!\n", __func__);
            goto bad_reg;

        case 7: /* Jazelle registers. */
            vmm_printf("%s: Jazelle not supported yet!\n", __func__);
            goto bad_reg;

        default:
            goto bad_reg;
    }

    return TRUE;

bad_reg:
    vmm_printf("%s: vcpu=%s opc1=%x opc2=%x CRn=%x CRm=%x (invalid)\n", __func__, vcpu->name, opc1, opc2, CRn, CRm);
    return FALSE;
}

/**
 * @brief 保存指定虚拟 CPU 的 CP14 上下文
 *
 * @param vcpu 需要保存 CP14 上下文的目标虚拟 CPU
 *
 * @details 空实现：客户机对 CP14 寄存器的所有访问始终陷入宿主，
 *          读写路径已实时同步私有上下文，因此无需额外保存动作。
 */
void cpu_vcpu_cp14_save(vmm_vcpu_t *vcpu)
{
    /* All CP14 register access by VCPU always trap hence,
     * we always have updated copy of CP14 registers.
     */
}

/**
 * @brief 恢复指定虚拟 CPU 的 CP14 上下文
 *
 * @param vcpu 需要恢复 CP14 上下文的目标虚拟 CPU
 *
 * @details 若宿主硬件不支持 ThumbEE 则直接返回；否则将 VCPU 私有
 *          cp14 上下文中的 TEECR、TEEHBR 写回宿主硬件寄存器。
 */
void cpu_vcpu_cp14_restore(vmm_vcpu_t *vcpu)
{
    struct arm_priv_cp14 *cp14 = &arm_private(vcpu)->cp14;

    /* Do nothing if:
     * 1. Host HW does not have ThumbEE feature
     */
    if (!cpu_supports_thumbee()) {
        return;
    }

    /* Restore ThumbEE registers */
    write_teecr(cp14->teecr);
    write_teehbr(cp14->teehbr);
}

/**
 * @brief 转储指定虚拟 CPU 的 CP14 上下文
 *
 * @param cdev 用于输出内容的字符设备
 * @param vcpu 需要转储 CP14 上下文的目标虚拟 CPU
 *
 * @details 若 VCPU 不具备 ARM_FEATURE_THUMB2EE 特性则直接返回；
 *          否则向 cdev 打印 TEECR、TEEHBR 两个 ThumbEE 寄存器的当前值。
 */
void cpu_vcpu_cp14_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    struct arm_priv_cp14 *cp14 = &arm_private(vcpu)->cp14;

    /* Do nothing if:
     * 1. VCPU does not have ThumbEE feature
     */
    if (!arm_feature(vcpu, ARM_FEATURE_THUMB2EE)) {
        return;
    }

    vmm_cdev_printf(cdev, "CP14 ThumbEE Registers\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x\n", "TEECR", cp14->teecr, "TEEHBR", cp14->teehbr);
}

/**
 * @brief 初始化指定虚拟 CPU 的 CP14 上下文
 *
 * @param vcpu 需要初始化 CP14 上下文的目标虚拟 CPU
 * @return 恒返回 VMM_OK，初始化不会失败
 *
 * @details 先将私有 cp14 上下文整体清零；若宿主硬件不支持 ThumbEE，
 *          则清除 VCPU 的 ARM_FEATURE_THUMB2EE 特性标志，使客户机访问
 *          ThumbEE 寄存器时始终产生未定义指令异常。
 */
int cpu_vcpu_cp14_init(vmm_vcpu_t *vcpu)
{
    struct arm_priv_cp14 *cp14 = &arm_private(vcpu)->cp14;

    /* Clear all CP14 registers */
    memset(cp14, 0, sizeof(*cp14));

    /* If host HW does not have ThumbEE then clear all
     * ThumbEE feature flag so that VCPU always gets
     * undefined exception when accessing ThumbEE registers.
     */
    if (!cpu_supports_thumbee()) {
        arm_clear_feature(vcpu, ARM_FEATURE_THUMB2EE);
    }

    return VMM_OK;
}

/**
 * @brief 反初始化指定虚拟 CPU 的 CP14 上下文
 *
 * @param vcpu 需要反初始化 CP14 上下文的目标虚拟 CPU
 * @return 恒返回 VMM_OK，反初始化不会失败
 *
 * @details 私有 cp14 上下文随 VCPU 私有区域统一释放，此处暂无额外工作。
 */
int cpu_vcpu_cp14_deinit(vmm_vcpu_t *vcpu)
{
    /* For now nothing to do here. */
    return VMM_OK;
}
