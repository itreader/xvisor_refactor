/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file cpu_vcpu_emulate.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 硬件辅助指令模拟的实现
 *
 * @details 实现 Aarch32 客户机陷入的指令模拟，包括条件检查、WFI/WFE、
 *          CP15 与 CP14 协处理器访问、CP0~CP13 与 VMRS 的浮点陷入转发、
 *          HVC/SMC 的 PSCI 调用，以及 load/store 访存模拟。
 */

#include <cpu_inline_asm.h>
#include <cpu_vcpu_cp14.h>
#include <cpu_vcpu_cp15.h>
#include <cpu_vcpu_emulate.h>
#include <cpu_vcpu_helper.h>
#include <cpu_vcpu_inject.h>
#include <cpu_vcpu_vfp.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_types.h>
#include <vmm_vcpu_irq.h>

#include <arm_features.h>
#include <emulate_psci.h>

/**
 * @brief 软件模拟条件指令的条件检查
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（本函数未使用）
 * @param regs 陷入时的架构寄存器集合
 * @param iss 陷入综合征寄存器（HSR）的指令具体综合征（ISS）字段
 * @return 条件成立返回 TRUE，条件不成立返回 FALSE
 *
 * @details 条件指令即使条件为 FALSE 也可能触发陷入，因此必须在软件中判断
 *          该指令是否真正执行。当 ISS 的 CV 位有效时直接取条件域；否则说明
 *          处于 Thumb 模式，需从 CPSR 的 IT 状态推导出条件，IT 为 0 表示
 *          无条件执行。随后按条件码模拟 Z、C、N、V 标志的组合判断，并对
 *          奇数条件码（除 AL 外）取反。
 */
static bool cpu_vcpu_condition_check(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t iss)
{
    bool     ret = FALSE;
    uint32_t cond;

    /* Condition check parameters */
    if (iss & ISS_CV_MASK) {
        cond = (iss & ISS_COND_MASK) >> ISS_COND_SHIFT;
    } else {
        /* This can happen in Thumb mode: examine IT state. */
        uint32_t it;

        it = ((regs->cpsr >> 8) & 0xFC) | ((regs->cpsr >> 25) & 0x3);

        /* it == 0 => unconditional. */
        if (it == 0) {
            return TRUE;
        }

        /* The cond for this insn works out as the top 4 bits. */
        cond = (it >> 4);
    }

    /* Emulate condition checking */
    switch (cond >> 1) {
        case 0:
            ret = (regs->cpsr & CPSR_ZERO_MASK) ? TRUE : FALSE;
            break;

        case 1:
            ret = (regs->cpsr & CPSR_CARRY_MASK) ? TRUE : FALSE;
            break;

        case 2:
            ret = (regs->cpsr & CPSR_NEGATIVE_MASK) ? TRUE : FALSE;
            break;

        case 3:
            ret = (regs->cpsr & CPSR_OVERFLOW_MASK) ? TRUE : FALSE;
            break;

        case 4:
            ret = (regs->cpsr & CPSR_CARRY_MASK) ? TRUE : FALSE;
            ret = (ret && !(regs->cpsr & CPSR_ZERO_MASK)) ? TRUE : FALSE;
            break;

        case 5:
            if (regs->cpsr & CPSR_NEGATIVE_MASK) {
                ret = (regs->cpsr & CPSR_OVERFLOW_MASK) ? TRUE : FALSE;
            } else {
                ret = (regs->cpsr & CPSR_OVERFLOW_MASK) ? FALSE : TRUE;
            }

            break;

        case 6:
            if (regs->cpsr & CPSR_NEGATIVE_MASK) {
                ret = (regs->cpsr & CPSR_OVERFLOW_MASK) ? TRUE : FALSE;
            } else {
                ret = (regs->cpsr & CPSR_OVERFLOW_MASK) ? FALSE : TRUE;
            }

            ret = (ret && !(regs->cpsr & CPSR_ZERO_MASK)) ? TRUE : FALSE;
            break;

        case 7:
            ret = TRUE;
            break;

        default:
            break;
    };

    if ((cond & 0x1) && (cond != 0xF)) {
        ret = !ret;
    }

    return ret;
}

/**
 * @brief 模拟 IT 块内的指令时更新 ITSTATE
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（本函数未使用）
 * @param regs 陷入时的架构寄存器集合，读写其 CPSR 的 IT 域
 *
 * @details 当 Thumb 模式的 IF-THEN 块中发生 IO 异常时，硬件不会更新 CPSR
 *          的 ITSTATE 域，因此这里手工执行 ITAdvance（参见 ARM DDI 0406C
 *          A-52 页）并把新的条件与 IT 位写回 CPSR。CPSR 不含 IT 状态时直接返回。
 */
static void cpu_vcpu_update_itstate(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    uint32_t itbits, cond;

    if (!(regs->cpsr & CPSR_IT_MASK)) {
        return;
    }

    cond   = (regs->cpsr & 0xe000) >> 13;
    itbits = (regs->cpsr & 0x1c00) >> (10 - 2);
    itbits |= (regs->cpsr & (0x3 << 25)) >> 25;

    /* Perform ITAdvance (see page A-52 in ARM DDI 0406C) */
    if ((itbits & 0x7) == 0) {
        itbits = cond = 0;
    } else {
        itbits = (itbits << 1) & 0x1f;
    }

    regs->cpsr &= ~CPSR_IT_MASK;
    regs->cpsr |= cond << 13;
    regs->cpsr |= (itbits & 0x1c) << (10 - 2);
    regs->cpsr |= (itbits & 0x3) << 25;
}

/**
 * @brief 模拟 WFI/WFE 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il 陷入指令长度（HSR 的 IL 位），非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss 陷入综合征寄存器（HSR）的指令具体综合征（ISS）字段
 * @return 恒返回 VMM_OK
 *
 * @details 条件不成立时直接跳过该指令。ISS 的 TI 位置位表示陷入的是 WFE，
 *          此时只让出调度；否则按 WFI 语义等待中断（超时参数为 0，即使用
 *          默认超时）。最后按指令长度推进 PC，并在 Thumb 模式下更新 ITSTATE。
 */
int cpu_vcpu_emulate_wfi_wfe(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    /* Check instruction condition */
    if (!cpu_vcpu_condition_check(vcpu, regs, iss)) {
        /* Skip this instruction */
        goto done;
    }

    /* If WFE trapped then only yield */
    if (iss & ISS_WFI_WFE_TI_MASK) {
        vmm_scheduler_yield();
        goto done;
    }

    /* Wait for irq with default timeout */
    vmm_vcpu_irq_wait_timeout(vcpu, 0);

done:
    /* Next instruction */
    regs->pc += (il) ? 4 : 2;

    /* Update ITSTATE for Thumb mode */
    if (regs->cpsr & CPSR_THUMB_ENABLED) {
        cpu_vcpu_update_itstate(vcpu, regs);
    }

    return VMM_OK;
}

/**
 * @brief 模拟 MCR/MRC CP15 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il 陷入指令长度（HSR 的 IL 位），非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss 陷入综合征寄存器（HSR）的指令具体综合征（ISS）字段
 * @return 模拟成功返回 VMM_OK，协处理器寄存器未被建模返回 VMM_ERR_FAIL
 *
 * @details 条件不成立时直接跳过该指令。否则从 ISS 解出 opc1、opc2、CRn、CRm
 *          与 Rt，并按 DIR 位区分方向：MRC 调用 cpu_vcpu_cp15_read() 取值后
 *          写入 Rt；MCR 先读取 Rt，再调用 cpu_vcpu_cp15_write() 写回。模拟
 *          成功（rc 为 VMM_OK）时才推进 PC，并在 Thumb 模式下更新 ITSTATE。
 */
int cpu_vcpu_emulate_mcr_mrc_cp15(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    int      rc = VMM_OK;
    uint32_t opc2, opc1, CRn, Rt, CRm, t;

    /* Check instruction condition */
    if (!cpu_vcpu_condition_check(vcpu, regs, iss)) {
        /* Skip this instruction */
        goto done;
    }

    /* More MCR/MRC parameters */
    opc2 = (iss & ISS_MCR_MRC_OPC2_MASK) >> ISS_MCR_MRC_OPC2_SHIFT;
    opc1 = (iss & ISS_MCR_MRC_OPC1_MASK) >> ISS_MCR_MRC_OPC1_SHIFT;
    CRn  = (iss & ISS_MCR_MRC_CRN_MASK) >> ISS_MCR_MRC_CRN_SHIFT;
    Rt   = (iss & ISS_MCR_MRC_RT_MASK) >> ISS_MCR_MRC_RT_SHIFT;
    CRm  = (iss & ISS_MCR_MRC_CRM_MASK) >> ISS_MCR_MRC_CRM_SHIFT;

    if (iss & ISS_MCR_MRC_DIR_MASK) {
        /* MRC CP15 */
        if (!cpu_vcpu_cp15_read(vcpu, regs, opc1, opc2, CRn, CRm, &t)) {
            rc = VMM_ERR_FAIL;
        }

        if (!rc) {
            cpu_vcpu_reg_write(vcpu, regs, Rt, t);
        }
    } else {
        /* MCR CP15 */
        t = cpu_vcpu_reg_read(vcpu, regs, Rt);

        if (!cpu_vcpu_cp15_write(vcpu, regs, opc1, opc2, CRn, CRm, t)) {
            rc = VMM_ERR_FAIL;
        }
    }

done:

    if (!rc) {
        /* Next instruction */
        regs->pc += (il) ? 4 : 2;

        /* Update ITSTATE for Thumb mode */
        if (regs->cpsr & CPSR_THUMB_ENABLED) {
            cpu_vcpu_update_itstate(vcpu, regs);
        }
    }

    return rc;
}

/**
 * @brief 模拟 MCRR/MRRC CP15 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（尚未使用）
 * @param regs 陷入时的架构寄存器集合（尚未使用）
 * @param il 陷入指令长度（HSR 的 IL 位，尚未使用）
 * @param iss 陷入综合征寄存器（HSR）的指令具体综合征（ISS）字段（尚未使用）
 * @return 总是返回 VMM_ERR_FAIL
 *
 * @details TODO：后续实现。双寄存器访问 CP15 的模拟尚未实现，陷入一律按失败处理。
 */
int cpu_vcpu_emulate_mcrr_mrrc_cp15(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    return VMM_ERR_FAIL;
}

/**
 * @brief 模拟 MCR/MRC CP14 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il 陷入指令长度（HSR 的 IL 位），非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss 陷入综合征寄存器（HSR）的指令具体综合征（ISS）字段
 * @return 模拟成功返回 VMM_OK，协处理器寄存器未被建模返回 VMM_ERR_FAIL
 *
 * @details 流程与 CP15 相同：条件不成立时跳过指令；否则从 ISS 解出 opc1、
 *          opc2、CRn、CRm 与 Rt，按 DIR 位选择 cpu_vcpu_cp14_read()（MRC，
 *          结果写回 Rt）或 cpu_vcpu_cp14_write()（MCR，数据来自 Rt）。模拟
 *          成功时才推进 PC，并在 Thumb 模式下更新 ITSTATE。
 */
int cpu_vcpu_emulate_mcr_mrc_cp14(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    int      rc = VMM_OK;
    uint32_t opc2, opc1, CRn, Rt, CRm, t;

    /* Check instruction condition */
    if (!cpu_vcpu_condition_check(vcpu, regs, iss)) {
        /* Skip this instruction */
        goto done;
    }

    /* More MCR/MRC parameters */
    opc2 = (iss & ISS_MCR_MRC_OPC2_MASK) >> ISS_MCR_MRC_OPC2_SHIFT;
    opc1 = (iss & ISS_MCR_MRC_OPC1_MASK) >> ISS_MCR_MRC_OPC1_SHIFT;
    CRn  = (iss & ISS_MCR_MRC_CRN_MASK) >> ISS_MCR_MRC_CRN_SHIFT;
    Rt   = (iss & ISS_MCR_MRC_RT_MASK) >> ISS_MCR_MRC_RT_SHIFT;
    CRm  = (iss & ISS_MCR_MRC_CRM_MASK) >> ISS_MCR_MRC_CRM_SHIFT;

    if (iss & ISS_MCR_MRC_DIR_MASK) {
        /* MRC CP14 */
        if (!cpu_vcpu_cp14_read(vcpu, regs, opc1, opc2, CRn, CRm, &t)) {
            rc = VMM_ERR_FAIL;
        }

        if (!rc) {
            cpu_vcpu_reg_write(vcpu, regs, Rt, t);
        }
    } else {
        /* MCR CP14 */
        t = cpu_vcpu_reg_read(vcpu, regs, Rt);

        if (!cpu_vcpu_cp14_write(vcpu, regs, opc1, opc2, CRn, CRm, t)) {
            rc = VMM_ERR_FAIL;
        }
    }

done:

    if (!rc) {
        /* Next instruction */
        regs->pc += (il) ? 4 : 2;

        /* Update ITSTATE for Thumb mode */
        if (regs->cpsr & CPSR_THUMB_ENABLED) {
            cpu_vcpu_update_itstate(vcpu, regs);
        }
    }

    return rc;
}

/**
 * @brief 模拟 MRRC CP14 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（尚未使用）
 * @param regs 陷入时的架构寄存器集合（尚未使用）
 * @param il 陷入指令长度（HSR 的 IL 位，尚未使用）
 * @param iss 陷入综合征寄存器（HSR）的指令具体综合征（ISS）字段（尚未使用）
 * @return 总是返回 VMM_ERR_FAIL
 *
 * @details TODO：后续实现。双寄存器读取 CP14 的模拟尚未实现，陷入一律按失败处理。
 */
int cpu_vcpu_emulate_mrrc_cp14(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    return VMM_ERR_FAIL;
}

/**
 * @brief 模拟 LDC/STC CP14 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（尚未使用）
 * @param regs 陷入时的架构寄存器集合（尚未使用）
 * @param il 陷入指令长度（HSR 的 IL 位，尚未使用）
 * @param iss 陷入综合征寄存器（HSR）的指令具体综合征（ISS）字段（尚未使用）
 * @return 总是返回 VMM_ERR_FAIL
 *
 * @details TODO：后续实现。协处理器块加载/存储（CP14）的模拟尚未实现，
 *          陷入一律按失败处理。
 */
int cpu_vcpu_emulate_ldc_stc_cp14(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    return VMM_ERR_FAIL;
}

/**
 * @brief 模拟 CP0 到 CP13 协处理器访问指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il 陷入指令长度（HSR 的 IL 位），非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss 陷入综合征寄存器（HSR）的指令具体综合征（ISS）字段
 * @return 转交 VFP 处理或跳过指令时返回 VMM_OK，其余协处理器返回 VMM_ERR_FAIL
 *
 * @details 条件不成立时直接跳过该指令。ISS 的 ASIMD 位置位（CP10/CP11 的
 *          Advanced SIMD 访问）或协处理器号为 10、11 时，转交
 *          cpu_vcpu_vfp_trap() 处理；此时 next_inst 为 FALSE，本函数不推进
 *          PC，由客户机重新执行该指令。注意 ASIMD 分支传入的 is_asimd 仍为
 *          FALSE。其它协处理器号（含 CP0~CP9、CP12、CP13）未建模，返回失败，
 *          失败时不推进 PC。
 */
int cpu_vcpu_emulate_cp0_cp13(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    int      rc = VMM_OK;
    uint32_t coproc;
    bool     next_inst = TRUE, is_asimd = FALSE;

    /* Check instruction condition */
    if (!cpu_vcpu_condition_check(vcpu, regs, iss)) {
        /* Skip this instruction */
        goto done;
    }

    if (iss & ISS_CP0_TO_CP13_ASIMD_MASK) {
        /* Forward ASIMD trap to VFP trap handler */
        rc        = cpu_vcpu_vfp_trap(vcpu, regs, il, iss, is_asimd);
        next_inst = FALSE;
    } else {
        /* Determine coprocessor number */
        coproc = (iss & ISS_CP0_TO_CP13_COPROC_MASK) >> ISS_CP0_TO_CP13_COPROC_SHIFT;

        /* Handle coprocessor traps */
        switch (coproc) {
            case 10:
            case 11:
                /* Forward CP10 & CP11 access to VFP trap handler */
                rc        = cpu_vcpu_vfp_trap(vcpu, regs, il, iss, is_asimd);
                next_inst = FALSE;
                break;

            default:
                rc = VMM_ERR_FAIL;
        };
    }

done:

    if (!rc && next_inst) {
        /* Next instruction */
        regs->pc += (il) ? 4 : 2;

        /* Update ITSTATE for Thumb mode */
        if (regs->cpsr & CPSR_THUMB_ENABLED) {
            cpu_vcpu_update_itstate(vcpu, regs);
        }
    }

    return rc;
}

/**
 * @brief 模拟读取 FP 状态寄存器的 MRC/VMRS CP10 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il 陷入指令长度（HSR 的 IL 位），非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss 陷入综合征寄存器（HSR）的指令具体综合征（ISS）字段
 * @return 条件不成立时跳过指令并返回 VMM_OK，否则返回 cpu_vcpu_vfp_trap() 的返回值
 *
 * @details VMRS 本质上是向 CP10 的 MRC 访问，条件成立时统一转交
 *          cpu_vcpu_vfp_trap()（is_asimd 传 FALSE），由其放开 VFP/ASIMD 陷入
 *          并恢复浮点上下文后让客户机重新执行该指令。
 */
int cpu_vcpu_emulate_vmrs(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    /* Check instruction condition */
    if (!cpu_vcpu_condition_check(vcpu, regs, iss)) {
        /* Skip this instruction */
        regs->pc += (il) ? 4 : 2;

        /* Update ITSTATE for Thumb mode */
        if (regs->cpsr & CPSR_THUMB_ENABLED) {
            cpu_vcpu_update_itstate(vcpu, regs);
        }

        return VMM_OK;
    }

    /* Forward VMRS/VMSR instruction trap to VFP/ASIMD trap handler */
    return cpu_vcpu_vfp_trap(vcpu, regs, il, iss, FALSE);
}

/**
 * @brief 模拟 Jazelle 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（尚未使用）
 * @param regs 陷入时的架构寄存器集合（尚未使用）
 * @param il 陷入指令长度（HSR 的 IL 位，尚未使用）
 * @param iss 陷入综合征寄存器（HSR）的指令具体综合征（ISS）字段（尚未使用）
 * @return 总是返回 VMM_ERR_FAIL
 *
 * @details TODO：后续实现。Jazelle（Java 字节码）执行状态的模拟尚未实现，
 *          陷入一律按失败处理。
 */
int cpu_vcpu_emulate_jazelle(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    return VMM_ERR_FAIL;
}

/**
 * @brief 模拟 BXJ 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（尚未使用）
 * @param regs 陷入时的架构寄存器集合（尚未使用）
 * @param il 陷入指令长度（HSR 的 IL 位，尚未使用）
 * @param iss 陷入综合征寄存器（HSR）的指令具体综合征（ISS）字段（尚未使用）
 * @return 总是返回 VMM_ERR_FAIL
 *
 * @details TODO：后续实现。BXJ（带 Jazelle 状态切换的返回）指令的模拟尚未实现，
 *          陷入一律按失败处理。
 */
int cpu_vcpu_emulate_bxj(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    return VMM_ERR_FAIL;
}

/**
 * @brief 按 PSCI 调用语义模拟 HVC 或 SMC 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il 陷入指令长度（HSR 的 IL 位，本函数未使用）
 * @param iss 陷入综合征寄存器（HSR）的指令具体综合征（ISS）字段，仅用于条件检查
 * @param is_smc 为 TRUE 表示 SMC 调用，为 FALSE 表示 HVC 调用
 * @return 恒返回 VMM_OK
 *
 * @details 条件不成立时直接返回 VMM_OK（注意：此时并不推进 PC）。否则调用
 *          emulate_psci_call() 按客户机协商的 PSCI 版本处理该调用；处理失败
 *          （函数 ID 未知或版本不支持）时向客户机注入未定义指令异常，对本层
 *          而言仍视为陷入已处理完毕。
 */
static int do_psci_call(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, bool is_smc)
{
    int rc;

    /* Check instruction condition */
    if (!cpu_vcpu_condition_check(vcpu, regs, iss)) {
        /* Skip this instruction */
        return VMM_OK;
    }

    /* Treat this as PSCI call and emulate it */
    rc = emulate_psci_call(vcpu, regs, is_smc);

    if (rc) {
        /* Inject undefined exception */
        cpu_vcpu_inject_undef(vcpu, regs);
    }

    return VMM_OK;
}

/**
 * @brief 模拟 HVC 指令（超级调用）
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il 陷入指令长度（HSR 的 IL 位，透传给 do_psci_call()，其内部未使用）
 * @param iss 陷入综合征寄存器（HSR）的指令具体综合征（ISS）字段，透传给 do_psci_call()
 * @return 透传 do_psci_call() 的返回值，即 VMM_OK
 *
 * @details 将该陷入按非 SMC（HVC）方式的 PSCI 调用处理。
 */
int cpu_vcpu_emulate_hvc(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    return do_psci_call(vcpu, regs, il, iss, FALSE);
}

/**
 * @brief 模拟 SMC 指令（系统监控调用）
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il 陷入指令长度（HSR 的 IL 位，透传给 do_psci_call()，其内部未使用）
 * @param iss 陷入综合征寄存器（HSR）的指令具体综合征（ISS）字段，透传给 do_psci_call()
 * @return 透传 do_psci_call() 的返回值，即 VMM_OK
 *
 * @details 将该陷入按 SMC 方式的 PSCI 调用处理。
 */
int cpu_vcpu_emulate_smc(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    return do_psci_call(vcpu, regs, il, iss, TRUE);
}

/**
 * @brief 对立即数做符号扩展并截断到指定宽度
 *
 * @param imm 待扩展的立即数
 * @param len imm 的有效位宽，bit[len-1] 视为符号位
 * @param bits 扩展结果保留的位数
 * @return 符号扩展后按 bits 位掩码截断的 32 位值
 *
 * @details 符号位为 1 时把 len 以上的所有位置 1，否则保持原值，最后只保留
 *          低 bits 位。
 */
static inline uint32_t arm_sign_extend(uint32_t imm, uint32_t len, uint32_t bits)
{
    if (imm & (1 << (len - 1))) {
        imm = imm | (~((1 << len) - 1));
    }

    return imm & ((1 << bits) - 1);
}

/**
 * @brief 模拟客户机 load 指令的访存
 *
 * @param vcpu 触发数据异常的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il 陷入指令长度（HSR 的 IL 位），非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss 陷入综合征寄存器（HSR）的指令具体综合征（ISS）字段，含访问宽度与目标寄存器
 * @param ipa 触发异常的客户机物理地址
 * @return 成功返回 VMM_OK，访问宽度不支持或设备模拟失败返回对应错误码
 *
 * @details 数据大小端由 CPSR 的大端使能位决定。从 ISS 解出访问宽度 sas、是否
 *          符号扩展 sse 与目标寄存器 srt（sas 为 2 即 32 位访问时强制不做符号
 *          扩展），按 8/16/32 位通过设备模拟框架读取数据，必要时符号扩展后写入
 *          srt；sas 为其它值时返回 VMM_ERR_FAIL。读取成功后推进 PC，并在 Thumb
 *          模式下更新 ITSTATE。
 */
int cpu_vcpu_emulate_load(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, physical_addr_t ipa)
{
    int                                rc;
    uint8_t                            data8;
    uint16_t                           data16;
    uint32_t                           data32, sas, sse, srt;
    enum vmm_device_emulate_endianness data_endian;

    if (regs->cpsr & CPSR_BE_ENABLED) {
        data_endian = VMM_DEVICE_EMULATE_BIG_ENDIAN;
    } else {
        data_endian = VMM_DEVICE_EMULATE_LITTLE_ENDIAN;
    }

    sas = (iss & ISS_ABORT_SAS_MASK) >> ISS_ABORT_SAS_SHIFT;
    sse = (iss & ISS_ABORT_SSE_MASK) >> ISS_ABORT_SSE_SHIFT;
    srt = (iss & ISS_ABORT_SRT_MASK) >> ISS_ABORT_SRT_SHIFT;

    sse = (sas == 2) ? 0 : sse;

    switch (sas) {
        case 0:
            rc = vmm_device_emulate_emulate_read(vcpu, ipa, &data8, sizeof(data8), data_endian);

            if (!rc) {
                if (sse) {
                    cpu_vcpu_reg_write(vcpu, regs, srt, arm_sign_extend(data8, 8, 32));
                } else {
                    cpu_vcpu_reg_write(vcpu, regs, srt, data8);
                }
            }

            break;

        case 1:
            rc = vmm_device_emulate_emulate_read(vcpu, ipa, &data16, sizeof(data16), data_endian);

            if (!rc) {
                if (sse) {
                    cpu_vcpu_reg_write(vcpu, regs, srt, arm_sign_extend(data16, 16, 32));
                } else {
                    cpu_vcpu_reg_write(vcpu, regs, srt, data16);
                }
            }

            break;

        case 2:
            rc = vmm_device_emulate_emulate_read(vcpu, ipa, &data32, sizeof(data32), data_endian);

            if (!rc) {
                cpu_vcpu_reg_write(vcpu, regs, srt, data32);
            }

            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    };

    if (!rc) {
        /* Next instruction */
        regs->pc += (il) ? 4 : 2;

        /* Update ITSTATE for Thumb mode */
        if (regs->cpsr & CPSR_THUMB_ENABLED) {
            cpu_vcpu_update_itstate(vcpu, regs);
        }
    }

    return rc;
}

/**
 * @brief 模拟客户机 store 指令的访存
 *
 * @param vcpu 触发数据异常的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il 陷入指令长度（HSR 的 IL 位），非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss 陷入综合征寄存器（HSR）的指令具体综合征（ISS）字段，含访问宽度与源寄存器
 * @param ipa 触发异常的客户机物理地址
 * @return 成功返回 VMM_OK，访问宽度不支持或设备模拟失败返回对应错误码
 *
 * @details 数据大小端由 CPSR 的大端使能位决定。从 ISS 解出访问宽度 sas 与源
 *          寄存器 srt，按 8/16/32 位读取 srt 的内容（sas 为其它值时返回
 *          VMM_ERR_FAIL），再通过设备模拟框架写入 ipa。写入成功后推进 PC，
 *          并在 Thumb 模式下更新 ITSTATE。
 */
int cpu_vcpu_emulate_store(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, physical_addr_t ipa)
{
    int                                rc;
    uint8_t                            data8;
    uint16_t                           data16;
    uint32_t                           data32, sas, srt;
    enum vmm_device_emulate_endianness data_endian;

    if (regs->cpsr & CPSR_BE_ENABLED) {
        data_endian = VMM_DEVICE_EMULATE_BIG_ENDIAN;
    } else {
        data_endian = VMM_DEVICE_EMULATE_LITTLE_ENDIAN;
    }

    sas = (iss & ISS_ABORT_SAS_MASK) >> ISS_ABORT_SAS_SHIFT;
    srt = (iss & ISS_ABORT_SRT_MASK) >> ISS_ABORT_SRT_SHIFT;

    switch (sas) {
        case 0:
            data8 = cpu_vcpu_reg_read(vcpu, regs, srt);
            rc    = vmm_device_emulate_emulate_write(vcpu, ipa, &data8, sizeof(data8), data_endian);
            break;

        case 1:
            data16 = cpu_vcpu_reg_read(vcpu, regs, srt);
            rc     = vmm_device_emulate_emulate_write(vcpu, ipa, &data16, sizeof(data16), data_endian);
            break;

        case 2:
            data32 = cpu_vcpu_reg_read(vcpu, regs, srt);
            rc     = vmm_device_emulate_emulate_write(vcpu, ipa, &data32, sizeof(data32), data_endian);
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    };

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!rc) {
        /* Next instruction */
        regs->pc += (il) ? 4 : 2;

        /* Update ITSTATE for Thumb mode */
        if (regs->cpsr & CPSR_THUMB_ENABLED) {
            cpu_vcpu_update_itstate(vcpu, regs);
        }
    }

    return rc;
}
