/**
 * Copyright (c) 2013 Sukanto Ghosh.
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
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief 硬件辅助指令模拟的实现
 *
 * @details 实现 Aarch64/Aarch32 客户机陷入的指令模拟，包括条件检查、
 *          WFI/WFE、CP15 与 CP14 协处理器访问、SIMD/浮点陷入转发、
 *          HVC/SMC 的 PSCI 调用、MSR/MRS 系统寄存器访问以及
 *          load/store 访存模拟。
 */

#include <arm_features.h>
#include <cpu_inline_asm.h>
#include <cpu_vcpu_emulate.h>
#include <cpu_vcpu_helper.h>
#include <cpu_vcpu_inject.h>
#include <cpu_vcpu_sysregs.h>
#include <cpu_vcpu_vfp.h>
#include <emulate_psci.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_scheduler.h>
#include <vmm_stdio.h>
#include <vmm_types.h>
#include <vmm_vcpu_irq.h>

/**
 * @brief 软件模拟条件指令的条件检查
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param iss ESR 的指令具体综合征（ISS）字段
 * @return 条件成立返回 TRUE，条件不成立返回 FALSE
 *
 * @details 条件指令即使条件为 FALSE 也可能触发陷入，因此必须在软件中判断
 *          该指令是否真正执行。当 ISS 的 CV 位有效时直接取条件域；否则
 *          说明处于 Thumb 模式，需从 PSTATE 的 IT 状态推导出条件，IT 为 0
 *          表示无条件执行。随后按条件码模拟 Z、C、N、V 标志的组合判断，
 *          并对奇数条件码（除 AL 外）取反。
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

        it = ((regs->pstate >> 8) & 0xFC) | ((regs->pstate >> 25) & 0x3);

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
            ret = (regs->pstate & PSR_ZERO_MASK) ? TRUE : FALSE;
            break;

        case 1:
            ret = (regs->pstate & PSR_CARRY_MASK) ? TRUE : FALSE;
            break;

        case 2:
            ret = (regs->pstate & PSR_NEGATIVE_MASK) ? TRUE : FALSE;
            break;

        case 3:
            ret = (regs->pstate & PSR_OVERFLOW_MASK) ? TRUE : FALSE;
            break;

        case 4:
            ret = (regs->pstate & PSR_CARRY_MASK) ? TRUE : FALSE;
            ret = (ret && !(regs->pstate & PSR_ZERO_MASK)) ? TRUE : FALSE;
            break;

        case 5:
            if (regs->pstate & PSR_NEGATIVE_MASK) {
                ret = (regs->pstate & PSR_OVERFLOW_MASK) ? TRUE : FALSE;
            } else {
                ret = (regs->pstate & PSR_OVERFLOW_MASK) ? FALSE : TRUE;
            }

            break;

        case 6:
            if (regs->pstate & PSR_NEGATIVE_MASK) {
                ret = (regs->pstate & PSR_OVERFLOW_MASK) ? TRUE : FALSE;
            } else {
                ret = (regs->pstate & PSR_OVERFLOW_MASK) ? FALSE : TRUE;
            }

            ret = (ret && !(regs->pstate & PSR_ZERO_MASK)) ? TRUE : FALSE;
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
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 *
 * @details 当 Thumb 模式的 IF-THEN 块中发生 IO 异常时，硬件不会更新 CPSR
 *          的 ITSTATE 域，因此这里手工执行 ITAdvance（参见 ARM DDI 0406C
 *          A-52 页）并把新的条件与 IT 位写回 PSTATE。
 */
static void cpu_vcpu_update_itstate(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    uint32_t itbits, cond;

    if (!(regs->pstate & PSR_IT_MASK)) {
        return;
    }

    cond   = (regs->pstate & 0xe000) >> 13;
    itbits = (regs->pstate & 0x1c00) >> (10 - 2);
    itbits |= (regs->pstate & (0x3 << 25)) >> 25;

    /* Perform ITAdvance (see page A-52 in ARM DDI 0406C) */
    if ((itbits & 0x7) == 0) {
        itbits = cond = 0;
    } else {
        itbits = (itbits << 1) & 0x1f;
    }

    regs->pstate &= ~PSR_IT_MASK;
    regs->pstate |= cond << 13;
    regs->pstate |= (itbits & 0x1c) << (10 - 2);
    regs->pstate |= (itbits & 0x3) << 25;
}

/**
 * @brief 模拟 WFI/WFE 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss ESR 的指令具体综合征（ISS）字段
 * @return 恒返回 VMM_OK
 *
 * @details 条件不成立时直接跳过该指令。ISS 的 TI 位置位表示陷入的是 WFE，
 *          此时只让出调度；否则按 WFI 语义等待中断（使用默认超时）。最后
 *          按指令长度推进 PC，并在 Thumb 模式下更新 ITSTATE。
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
    if (regs->pstate & PSR_THUMB_ENABLED) {
        cpu_vcpu_update_itstate(vcpu, regs);
    }

    return VMM_OK;
}

/**
 * @brief 模拟 Aarch32 客户机的 MCR/MRC CP15 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss ESR 的指令具体综合征（ISS）字段
 * @return 模拟成功返回 VMM_OK，协处理器寄存器未被建模返回 VMM_ERR_FAIL
 *
 * @details 条件不成立时直接跳过该指令。否则从 ISS 解出 opc1、opc2、CRn、
 *          CRm 与 Rt，并按 DIR 位区分方向：MRC 通过 cpu_vcpu_cp15_read()
 *          取值再写入 Rt；MCR 先读取 Rt，再通过 cpu_vcpu_cp15_write() 写回。
 *          模拟成功时推进 PC，并在 Thumb 模式下更新 ITSTATE。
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
            cpu_vcpu_reg64_write(vcpu, regs, Rt, t);
        }
    } else {
        /* MCR CP15 */
        t = cpu_vcpu_reg64_read(vcpu, regs, Rt);

        if (!cpu_vcpu_cp15_write(vcpu, regs, opc1, opc2, CRn, CRm, t)) {
            rc = VMM_ERR_FAIL;
        }
    }

done:

    if (!rc) {
        /* Next instruction */
        regs->pc += (il) ? 4 : 2;

        /* Update ITSTATE for Thumb mode */
        if (regs->pstate & PSR_THUMB_ENABLED) {
            cpu_vcpu_update_itstate(vcpu, regs);
        }
    }

    return rc;
}

/**
 * @brief 模拟 Aarch32 客户机的 MCRR/MRRC CP15 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（尚未使用）
 * @param regs 陷入时的架构寄存器集合（尚未使用）
 * @param il ESR 的 IL 位（尚未使用）
 * @param iss ESR 的指令具体综合征（ISS）字段（尚未使用）
 * @return 总是返回 VMM_ERR_FAIL
 *
 * @details TODO：双寄存器访问 CP15 的模拟尚未实现，陷入一律按失败处理。
 */
int cpu_vcpu_emulate_mcrr_mrrc_cp15(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    return VMM_ERR_FAIL;
}

/**
 * @brief 模拟 Aarch32 客户机的 MCR/MRC CP14 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss ESR 的指令具体综合征（ISS）字段
 * @return 模拟成功返回 VMM_OK，协处理器寄存器未被建模返回 VMM_ERR_FAIL
 *
 * @details 与 CP15 流程相同：条件不成立时跳过指令；否则从 ISS 解出 opc1、
 *          opc2、CRn、CRm 与 Rt，按 DIR 位选择 cpu_vcpu_cp14_read()（MRC，
 *          结果写回 Rt）或 cpu_vcpu_cp14_write()（MCR，数据来自 Rt）。
 *          模拟成功时推进 PC，并在 Thumb 模式下更新 ITSTATE。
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
            cpu_vcpu_reg64_write(vcpu, regs, Rt, t);
        }
    } else {
        /* MCR CP14 */
        t = cpu_vcpu_reg64_read(vcpu, regs, Rt);

        if (!cpu_vcpu_cp14_write(vcpu, regs, opc1, opc2, CRn, CRm, t)) {
            rc = VMM_ERR_FAIL;
        }
    }

done:

    if (!rc) {
        /* Next instruction */
        regs->pc += (il) ? 4 : 2;

        /* Update ITSTATE for Thumb mode */
        if (regs->pstate & PSR_THUMB_ENABLED) {
            cpu_vcpu_update_itstate(vcpu, regs);
        }
    }

    return rc;
}

/**
 * @brief 模拟 Aarch32 客户机的 MCRR/MRRC CP14 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（尚未使用）
 * @param regs 陷入时的架构寄存器集合（尚未使用）
 * @param il ESR 的 IL 位（尚未使用）
 * @param iss ESR 的指令具体综合征（ISS）字段（尚未使用）
 * @return 总是返回 VMM_ERR_FAIL
 *
 * @details TODO：双寄存器访问 CP14 的模拟尚未实现，陷入一律按失败处理。
 */
int cpu_vcpu_emulate_mcrr_mrrc_cp14(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    return VMM_ERR_FAIL;
}

/**
 * @brief 模拟 Aarch32 客户机的 LDC/STC CP14 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU（尚未使用）
 * @param regs 陷入时的架构寄存器集合（尚未使用）
 * @param il ESR 的 IL 位（尚未使用）
 * @param iss ESR 的指令具体综合征（ISS）字段（尚未使用）
 * @return 总是返回 VMM_ERR_FAIL
 *
 * @details TODO：协处理器块加载/存储（CP14）的模拟尚未实现，陷入一律按失败处理。
 */
int cpu_vcpu_emulate_ldc_stc_cp14(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    return VMM_ERR_FAIL;
}

/**
 * @brief 模拟 Advanced SIMD 与浮点寄存器访问陷入
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss ESR 的指令具体综合征（ISS）字段
 * @return 条件不成立时跳过指令并返回 VMM_OK，否则返回 cpu_vcpu_vfp_trap() 的返回值
 *
 * @details 本函数不解码具体的 SIMD/浮点指令，条件成立时直接转交 VFP 陷入
 *          处理程序；当前 VFP 陷入处理尚未实现，因此按失败返回。
 */
int cpu_vcpu_emulate_simd_fp_regs(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    /* Check instruction condition */
    if (!cpu_vcpu_condition_check(vcpu, regs, iss)) {
        /* Next instruction */
        regs->pc += (il) ? 4 : 2;

        /* Update ITSTATE for Thumb mode */
        if (regs->pstate & PSR_THUMB_ENABLED) {
            cpu_vcpu_update_itstate(vcpu, regs);
        }

        return VMM_OK;
    }

    /* Forward this to VFP trap handler */
    return cpu_vcpu_vfp_trap(vcpu, regs, il, iss);
}

/**
 * @brief 模拟 Aarch32 客户机读取 FP 状态寄存器的 MRC/VMRS CP10 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss ESR 的指令具体综合征（ISS）字段
 * @return 条件不成立时跳过指令并返回 VMM_OK，否则返回 cpu_vcpu_vfp_trap() 的返回值
 *
 * @details VMRS 本质上是向 CP10 的 MRC 访问，条件成立时同样转交 VFP 陷入
 *          处理程序；当前 VFP 陷入处理尚未实现，因此按失败返回。
 */
int cpu_vcpu_emulate_vmrs(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    /* Check instruction condition */
    if (!cpu_vcpu_condition_check(vcpu, regs, iss)) {
        /* Next instruction */
        regs->pc += (il) ? 4 : 2;

        /* Update ITSTATE for Thumb mode */
        if (regs->pstate & PSR_THUMB_ENABLED) {
            cpu_vcpu_update_itstate(vcpu, regs);
        }

        return VMM_OK;
    }

    /* Forward this to VFP trap handler */
    return cpu_vcpu_vfp_trap(vcpu, regs, il, iss);
}

/**
 * @brief 模拟 Aarch32 客户机的 FPU 执行状态异常陷入
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss ESR 的指令具体综合征（ISS）字段，携带 FPEXC 的异常位
 * @return 条件不成立时跳过指令并返回 VMM_OK，否则返回 cpu_vcpu_vfp_trap() 的返回值
 *
 * @details EC 为 FPEXC_A32 的陷入表示 Aarch32 浮点执行状态异常，条件成立时
 *          转交 VFP 陷入处理程序；当前 VFP 陷入处理尚未实现，因此按失败返回。
 */
int cpu_vcpu_emulate_fpexec_a32(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    /* Check instruction condition */
    if (!cpu_vcpu_condition_check(vcpu, regs, iss)) {
        /* Next instruction */
        regs->pc += (il) ? 4 : 2;

        /* Update ITSTATE for Thumb mode */
        if (regs->pstate & PSR_THUMB_ENABLED) {
            cpu_vcpu_update_itstate(vcpu, regs);
        }

        return VMM_OK;
    }

    /* Forward this to VFP trap handler */
    return cpu_vcpu_vfp_trap(vcpu, regs, il, iss);
}

/**
 * @brief 模拟 Aarch64 客户机的 FPU 执行状态异常陷入
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节指令
 * @param iss ESR 的指令具体综合征（ISS）字段，携带 FPEXC 的异常位
 * @return 条件不成立时跳过指令并返回 VMM_OK，否则返回 cpu_vcpu_vfp_trap() 的返回值
 *
 * @details EC 为 FPEXC_A64 的陷入表示 Aarch64 浮点执行状态异常，条件成立时
 *          转交 VFP 陷入处理程序；当前 VFP 陷入处理尚未实现，因此按失败返回。
 *          Aarch64 指令固定 4 字节，对应陷入的 il 恒为 1。
 */
int cpu_vcpu_emulate_fpexec_a64(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    /* Check instruction condition */
    if (!cpu_vcpu_condition_check(vcpu, regs, iss)) {
        /* Next instruction */
        regs->pc += (il) ? 4 : 2;

        /* Update ITSTATE for Thumb mode */
        if (regs->pstate & PSR_THUMB_ENABLED) {
            cpu_vcpu_update_itstate(vcpu, regs);
        }

        return VMM_OK;
    }

    /* Forward this to VFP trap handler */
    return cpu_vcpu_vfp_trap(vcpu, regs, il, iss);
}

/**
 * @brief 按 PSCI 调用语义模拟 HVC 或 SMC 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位（本函数未使用，陷入返回时 ELR 已指向下一条指令）
 * @param iss ESR 的指令具体综合征（ISS）字段（本函数未使用）
 * @param is_smc 为 TRUE 表示 SMC 调用，为 FALSE 表示 HVC 调用
 * @return 恒返回 VMM_OK
 *
 * @details 调用 emulate_psci_call() 按客户机协商的 PSCI 版本处理该调用；
 *          处理失败（函数 ID 未知或版本不支持）时向客户机注入未定义指令
 *          异常，对本层而言仍视为陷入已处理完毕。
 */
static int do_psci_call(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, bool is_smc)
{
    int rc;

    /* Treat this as PSCI call and emulate it */
    rc = emulate_psci_call(vcpu, regs, is_smc);

    if (rc) {
        /* Inject undefined exception */
        cpu_vcpu_inject_undef(vcpu, regs);
    }

    return VMM_OK;
}

/**
 * @brief 模拟 Aarch32 客户机的 HVC 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位（透传给 do_psci_call()，其内部未使用）
 * @param iss ESR 的指令具体综合征（ISS）字段（透传给 do_psci_call()）
 * @return 透传 do_psci_call() 的返回值，即 VMM_OK
 *
 * @details 将该陷入按非 SMC（HVC）方式的 PSCI 调用处理。
 */
int cpu_vcpu_emulate_hvc32(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    return do_psci_call(vcpu, regs, il, iss, FALSE);
}

/**
 * @brief 模拟 Aarch64 客户机的 HVC 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位（透传给 do_psci_call()，其内部未使用）
 * @param iss ESR 的指令具体综合征（ISS）字段（透传给 do_psci_call()）
 * @return 透传 do_psci_call() 的返回值，即 VMM_OK
 *
 * @details 将该陷入按非 SMC（HVC）方式的 PSCI 调用处理。
 */
int cpu_vcpu_emulate_hvc64(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    return do_psci_call(vcpu, regs, il, iss, FALSE);
}

/**
 * @brief 模拟 Aarch32 客户机的 SMC 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位（透传给 do_psci_call()，其内部未使用）
 * @param iss ESR 的指令具体综合征（ISS）字段（透传给 do_psci_call()）
 * @return 透传 do_psci_call() 的返回值，即 VMM_OK
 *
 * @details 将该陷入按 SMC 方式的 PSCI 调用处理。
 */
int cpu_vcpu_emulate_smc32(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    return do_psci_call(vcpu, regs, il, iss, TRUE);
}

/**
 * @brief 模拟 Aarch64 客户机的 SMC 指令
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位（透传给 do_psci_call()，其内部未使用）
 * @param iss ESR 的指令具体综合征（ISS）字段（透传给 do_psci_call()）
 * @return 透传 do_psci_call() 的返回值，即 VMM_OK
 *
 * @details 将该陷入按 SMC 方式的 PSCI 调用处理。
 */
int cpu_vcpu_emulate_smc64(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    return do_psci_call(vcpu, regs, il, iss, TRUE);
}

/**
 * @brief 模拟 Aarch64 客户机的 MSR/MRS 系统寄存器访问
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位（本函数未使用，Aarch64 指令固定 4 字节）
 * @param iss ESR 的指令具体综合征（ISS）字段，含系统寄存器编码与方向位
 * @return 模拟成功返回 VMM_OK，目标系统寄存器未被建模返回 VMM_ERR_NOTAVAIL
 *
 * @details ISS 的 bit0 指示方向：MRS 用 ISS 中的系统寄存器编码调用
 *          cpu_vcpu_sysregs_read() 取值并写入 Xt；MSR 先读取 Xt，再调用
 *          cpu_vcpu_sysregs_write() 写回。Xt 取自 ISS 的 RT 域。访问成功后
 *          PC 前进 4 字节，系统寄存器指令不涉及 Thumb IT 状态。
 */
int cpu_vcpu_emulate_msr_mrs_system(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss)
{
    uint64_t data;
    int      rc   = VMM_OK;
    int      Xt   = ((iss & ISS_RT_MASK) >> ISS_RT_SHIFT);
    bool     read = (!!(iss & ISS_SYSREG_READ));

    if (read) {
        if (!cpu_vcpu_sysregs_read(vcpu, regs, iss & ISS_SYSREG_MASK, &data)) {
            rc = VMM_ERR_NOTAVAIL;
        }

        if (!rc) {
            cpu_vcpu_reg64_write(vcpu, regs, Xt, data);
        }
    } else {
        data = cpu_vcpu_reg64_read(vcpu, regs, Xt);

        if (!cpu_vcpu_sysregs_write(vcpu, regs, iss & ISS_SYSREG_MASK, data)) {
            rc = VMM_ERR_NOTAVAIL;
        }
    }

    if (!rc) {
        /* Next instruction */
        regs->pc += 4;
    }

    return rc;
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
 * @brief 模拟客户机的 load 指令访存
 *
 * @param vcpu 触发数据异常的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss ESR 的指令具体综合征（ISS）字段，含访问宽度与目标寄存器
 * @param ipa 触发异常的客户机物理地址
 * @return 成功返回 VMM_OK，访问宽度不支持或设备模拟失败返回对应错误码
 *
 * @details 数据大小端由执行状态决定：Aarch32 看 CPSR 的 EE 位，Aarch64 看
 *          SCTLR_EL1.EE。从 ISS 解出访问宽度 sas、是否符号扩展 sse 与目标
 *          寄存器 srt（sas 为 2 即 32 位访问时强制不做符号扩展），按 8/16/32
 *          位通过设备模拟框架读取数据，必要时符号扩展后写入 srt。读取成功后
 *          推进 PC，并在 Thumb 模式下更新 ITSTATE。
 */
int cpu_vcpu_emulate_load(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, physical_addr_t ipa)
{
    int                                rc;
    uint8_t                            data8;
    uint16_t                           data16;
    uint32_t                           data32, sas, sse, srt;
    enum vmm_device_emulate_endianness data_endian;

    if (regs->pstate & PSR_MODE32) { /* Aarch32 VCPU */
        if (regs->pstate & CPSR_BE_ENABLED) {
            data_endian = VMM_DEVICE_EMULATE_BIG_ENDIAN;
        } else {
            data_endian = VMM_DEVICE_EMULATE_LITTLE_ENDIAN;
        }
    } else { /* Aarch64 VCPU */
        if (arm_private(vcpu)->sysregs.sctlr_el1 & SCTLR_EE_MASK) {
            data_endian = VMM_DEVICE_EMULATE_BIG_ENDIAN;
        } else {
            data_endian = VMM_DEVICE_EMULATE_LITTLE_ENDIAN;
        }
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
                    cpu_vcpu_reg64_write(vcpu, regs, srt, arm_sign_extend(data8, 8, 32));
                } else {
                    cpu_vcpu_reg64_write(vcpu, regs, srt, data8);
                }
            }

            break;

        case 1:
            rc = vmm_device_emulate_emulate_read(vcpu, ipa, &data16, sizeof(data16), data_endian);

            if (!rc) {
                if (sse) {
                    cpu_vcpu_reg64_write(vcpu, regs, srt, arm_sign_extend(data16, 16, 32));
                } else {
                    cpu_vcpu_reg64_write(vcpu, regs, srt, data16);
                }
            }

            break;

        case 2:
            rc = vmm_device_emulate_emulate_read(vcpu, ipa, &data32, sizeof(data32), data_endian);

            if (!rc) {
                cpu_vcpu_reg64_write(vcpu, regs, srt, data32);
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
        if (regs->pstate & PSR_THUMB_ENABLED) {
            cpu_vcpu_update_itstate(vcpu, regs);
        }
    }

    return rc;
}

/**
 * @brief 模拟客户机的 store 指令访存
 *
 * @param vcpu 触发数据异常的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合
 * @param il ESR 的 IL 位，非 0 表示 4 字节指令，0 表示 2 字节 Thumb 指令
 * @param iss ESR 的指令具体综合征（ISS）字段，含访问宽度与源寄存器
 * @param ipa 触发异常的客户机物理地址
 * @return 成功返回 VMM_OK，访问宽度不支持或设备模拟失败返回对应错误码
 *
 * @details 大小端选择与 load 模拟相同。从 ISS 解出访问宽度 sas 与源寄存器
 *          srt，按 8/16/32 位读取 srt 的低字节后经设备模拟框架写入客户机
 *          物理地址。写入成功后推进 PC，并在 Thumb 模式下更新 ITSTATE。
 */
int cpu_vcpu_emulate_store(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, physical_addr_t ipa)
{
    int                                rc;
    uint8_t                            data8;
    uint16_t                           data16;
    uint32_t                           data32, sas, srt;
    enum vmm_device_emulate_endianness data_endian;

    if (regs->pstate & PSR_MODE32) { /* Aarch32 VCPU */
        if (regs->pstate & CPSR_BE_ENABLED) {
            data_endian = VMM_DEVICE_EMULATE_BIG_ENDIAN;
        } else {
            data_endian = VMM_DEVICE_EMULATE_LITTLE_ENDIAN;
        }
    } else { /* Aarch64 VCPU */
        if (arm_private(vcpu)->sysregs.sctlr_el1 & SCTLR_EE_MASK) {
            data_endian = VMM_DEVICE_EMULATE_BIG_ENDIAN;
        } else {
            data_endian = VMM_DEVICE_EMULATE_LITTLE_ENDIAN;
        }
    }

    sas = (iss & ISS_ABORT_SAS_MASK) >> ISS_ABORT_SAS_SHIFT;
    srt = (iss & ISS_ABORT_SRT_MASK) >> ISS_ABORT_SRT_SHIFT;

    switch (sas) {
        case 0:
            data8 = cpu_vcpu_reg64_read(vcpu, regs, srt);
            rc    = vmm_device_emulate_emulate_write(vcpu, ipa, &data8, sizeof(data8), data_endian);
            break;

        case 1:
            data16 = cpu_vcpu_reg64_read(vcpu, regs, srt);
            rc     = vmm_device_emulate_emulate_write(vcpu, ipa, &data16, sizeof(data16), data_endian);
            break;

        case 2:
            data32 = cpu_vcpu_reg64_read(vcpu, regs, srt);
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
        if (regs->pstate & PSR_THUMB_ENABLED) {
            cpu_vcpu_update_itstate(vcpu, regs);
        }
    }

    return rc;
}
