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
 * @file cpu_interrupts.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief source code for handling cpu interrupts
 */

#include <cpu_defines.h>
#include <cpu_inline_asm.h>
#include <cpu_vcpu_emulate.h>
#include <cpu_vcpu_excep.h>
#include <cpu_vcpu_helper.h>
#include <vmm_error.h>
#include <vmm_host_irq.h>
#include <vmm_scheduler.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

/**
 * @brief 处理非预期的异常模式（向量表中的非法/保留入口）
 *
 * @param regs 异常入口保存的客户机/宿主寄存器上下文，用于打印用户寄存器
 * @param mode 向量入口传入的异常编号（EXC_* 常量），本函数未使用
 *
 * @details 从 EL2 系统寄存器读取 ESR/FAR/ELR 并解出 EC、IL、ISS，连同
 *          当前 CPU、VCPU 名字一并打印，随后 dump 用户寄存器并调用
 *          vmm_panic() 挂起系统，因此本函数不会返回。
 */
void do_bad_mode(arch_regs_t *regs, uint64_t mode)
{
    uint32_t    ec, il, iss;
    uint64_t    esr, far, elr;
    vmm_vcpu_t *vcpu;

    esr  = mrs(esr_el2);
    far  = mrs(far_el2);
    elr  = mrs(elr_el2);

    ec   = (esr & ESR_EC_MASK) >> ESR_EC_SHIFT;
    il   = (esr & ESR_IL_MASK) >> ESR_IL_SHIFT;
    iss  = (esr & ESR_ISS_MASK) >> ESR_ISS_SHIFT;

    vcpu = vmm_scheduler_current_vcpu();

    vmm_printf("%s: CPU%d VCPU=%s unexpected exception\n", __func__, vmm_smp_processor_id(), (vcpu) ? vcpu->name : "(NULL)");
    vmm_printf("%s: ESR=0x%016lx EC=0x%x IL=0x%x ISS=0x%x\n", __func__, esr, ec, il, iss);
    vmm_printf("%s: ELR=0x%016lx FAR=0x%016lx HPFAR=0x%016lx\n", __func__, elr, far, mrs(hpfar_el2));
    cpu_vcpu_dump_user_reg(regs);
    vmm_panic("%s: please reboot ...\n", __func__);
}

/**
 * @brief 处理同步异常（陷阱/中止），是 EL2 同步异常的统一分发入口
 *
 * @param regs 异常入口保存的寄存器上下文，透传给各模拟例程
 * @param mode 向量入口传入的异常编号（EXC_* 常量），本函数未使用
 *
 * @details 先读取 ESR 解出 EC/IL/ISS 并取 ELR/FAR。若 pstate 表明异常
 *          来自 EL2 自身（宿主代码不应产生陷阱）：其中 ISS 为 0 的
 *          A64 HVC 视为宿主主动让出 CPU 的调用，转交
 *          vmm_scheduler_preempt_orphan() 后返回；其余情况打印寄存器现场
 *          并 vmm_panic()。否则按 vcpu 上下文进入中断，以 EC 分发到
 *          WFI/WFE、CP15/CP14、SIMD/FPU、SMC/HVC、MSR/MRS 系统寄存器、
 *          第二阶段取指/数据中止（由 HPFAR 与 FAR 拼出故障物理地址）等
 *          模拟例程；未知或本不应出现的 EC 会把结果码置为 VMM_ERR_FAIL。
 *          处理失败时打印现场信息，若 VCPU 未处于 HALTED 状态则调用
 *          cpu_vcpu_halt() 停住该 VCPU，最后调用 vmm_scheduler_irq_exit()
 *          退出中断上下文。
 */
void do_sync(arch_regs_t *regs, uint64_t mode)
{
    int             rc = VMM_OK;
    uint32_t        ec, il, iss;
    uint64_t        esr, far, elr;
    physical_addr_t fipa = 0;
    vmm_vcpu_t     *vcpu;

    esr  = mrs(esr_el2);
    far  = mrs(far_el2);
    elr  = mrs(elr_el2);

    ec   = (esr & ESR_EC_MASK) >> ESR_EC_SHIFT;
    il   = (esr & ESR_IL_MASK) >> ESR_IL_SHIFT;
    iss  = (esr & ESR_ISS_MASK) >> ESR_ISS_SHIFT;

    vcpu = vmm_scheduler_current_vcpu();

    /* We dont expect any faults from hypervisor code itself
     * so, any trap we get from hypervisor mode means something
     * unexpected has occured.
     */
    if ((regs->pstate & PSR_EL_MASK) == PSR_EL_2) {
        if ((ec == EC_TRAP_HVC_A64) && (iss == 0)) {
            vmm_scheduler_preempt_orphan(regs);
            return;
        }

        vmm_printf("%s: CPU%d VCPU=%s unexpected exception\n", __func__, vmm_smp_processor_id(), (vcpu) ? vcpu->name : "(NULL)");
        vmm_printf("%s: ESR=0x%016lx EC=0x%x IL=0x%x ISS=0x%x\n", __func__, esr, ec, il, iss);
        vmm_printf("%s: ELR=0x%016lx FAR=0x%016lx HPFAR=0x%016lx\n", __func__, elr, far, mrs(hpfar_el2));
        cpu_vcpu_dump_user_reg(regs);
        vmm_panic("%s: please reboot ...\n", __func__);
    }

    vmm_scheduler_irq_enter(regs, TRUE);

    switch (ec) {
        case EC_UNKNOWN:
            /* We dont expect to get this trap so error */
            rc = VMM_ERR_FAIL;
            break;

        case EC_TRAP_WFI_WFE:
            /* WFI emulation */
            rc = cpu_vcpu_emulate_wfi_wfe(vcpu, regs, il, iss);
            break;

        case EC_TRAP_MCR_MRC_CP15_A32:
            /* MCR/MRC CP15 emulation */
            rc = cpu_vcpu_emulate_mcr_mrc_cp15(vcpu, regs, il, iss);
            break;

        case EC_TRAP_MCRR_MRRC_CP15_A32:
            /* MCRR/MRRC CP15 emulation */
            rc = cpu_vcpu_emulate_mcrr_mrrc_cp15(vcpu, regs, il, iss);
            break;

        case EC_TRAP_MCR_MRC_CP14_A32:
            /* MCR/MRC CP14 emulation */
            rc = cpu_vcpu_emulate_mcr_mrc_cp14(vcpu, regs, il, iss);
            break;

        case EC_TRAP_LDC_STC_CP14_A32:
            /* LDC/STC CP14 emulation */
            rc = cpu_vcpu_emulate_ldc_stc_cp14(vcpu, regs, il, iss);
            break;

        case EC_SIMD_FPU:
            /* Advanced SIMD and FPU emulation */
            rc = cpu_vcpu_emulate_simd_fp_regs(vcpu, regs, il, iss);
            break;

        case EC_FPEXC_A32:
            /* FPU execution faults from Aarch32 */
            rc = cpu_vcpu_emulate_fpexec_a32(vcpu, regs, il, iss);
            break;

        case EC_FPEXC_A64:
            /* FPU execution faults from Aarch64 */
            rc = cpu_vcpu_emulate_fpexec_a64(vcpu, regs, il, iss);
            break;

        case EC_TRAP_MRC_VMRS_CP10_A32:
            /* MRC (or VMRS) to CP10 for MVFR0, MVFR1 or FPSID */
            rc = cpu_vcpu_emulate_vmrs(vcpu, regs, il, iss);
            break;

        case EC_TRAP_MCRR_MRRC_CP14_A32:
            /* MRRC to CP14 emulation */
            rc = cpu_vcpu_emulate_mcrr_mrrc_cp14(vcpu, regs, il, iss);
            break;

        case EC_TRAP_SVC_A32:
        case EC_TRAP_SVC_A64:
            /* We dont expect to get these traps so error */
            rc = VMM_ERR_FAIL;
            break;

        case EC_TRAP_SMC_A32:
            /* SMC emulation for A32 guest */
            rc = cpu_vcpu_emulate_smc32(vcpu, regs, il, iss);
            break;

        case EC_TRAP_SMC_A64:
            /* SMC emulation for A64 guest */
            rc = cpu_vcpu_emulate_smc64(vcpu, regs, il, iss);
            break;

        case EC_TRAP_HVC_A32:
            /* HVC emulation for A32 guest */
            rc = cpu_vcpu_emulate_hvc32(vcpu, regs, il, iss);
            break;

        case EC_TRAP_HVC_A64:
            /* HVC emulation for A64 guest */
            rc = cpu_vcpu_emulate_hvc64(vcpu, regs, il, iss);
            break;

        case EC_TRAP_MSR_MRS_SYSTEM:
            /* MSR/MRS/SystemRegs emulation */
            rc = cpu_vcpu_emulate_msr_mrs_system(vcpu, regs, il, iss);
            break;

        case EC_TRAP_LWREL_INST_ABORT:
            /* Stage2 instruction abort */
            fipa = (mrs(hpfar_el2) & HPFAR_FIPA_MASK) >> HPFAR_FIPA_SHIFT;
            fipa = fipa << HPFAR_FIPA_PAGE_SHIFT;
            fipa = fipa | (mrs(far_el2) & HPFAR_FIPA_PAGE_MASK);
            rc   = cpu_vcpu_inst_abort(vcpu, regs, il, iss, fipa);
            break;

        case EC_TRAP_LWREL_DATA_ABORT:
            /* Stage2 data abort */
            fipa = (mrs(hpfar_el2) & HPFAR_FIPA_MASK) >> HPFAR_FIPA_SHIFT;
            fipa = fipa << HPFAR_FIPA_PAGE_SHIFT;
            fipa = fipa | (mrs(far_el2) & HPFAR_FIPA_PAGE_MASK);
            rc   = cpu_vcpu_data_abort(vcpu, regs, il, iss, fipa);
            break;

        case EC_CUREL_INST_ABORT:
        case EC_CUREL_DATA_ABORT:
        case EC_SERROR:
            /* We dont expect to get aborts from EL2 so error */
            rc = VMM_ERR_FAIL;
            break;

        case EC_PC_UNALIGNED:
        case EC_SP_UNALIGNED:
            /* We dont expect to get alignment faults from EL2 */
            rc = VMM_ERR_FAIL;
            break;

        default:
            /* Unhandled or unknown EC value so error */
            rc = VMM_ERR_FAIL;
            break;
    };

    if (rc) {
        vmm_printf("%s: CPU%d VCPU=%s sync failed (error %d)\n", __func__, vmm_smp_processor_id(), (vcpu) ? vcpu->name : "(NULL)", rc);
        vmm_printf("%s: ESR=0x%016lx EC=0x%x IL=0x%x ISS=0x%x\n", __func__, esr, ec, il, iss);
        vmm_printf("%s: ELR=0x%016lx FAR=0x%016lx HPFAR=0x%016lx\n", __func__, elr, far, mrs(hpfar_el2));

        if (vmm_manager_vcpu_get_state(vcpu) != VMM_VCPU_STATE_HALTED) {
            cpu_vcpu_halt(vcpu, regs);
        }
    }

    vmm_scheduler_irq_exit(regs);
}

/**
 * @brief 处理 EL2 收到的物理 IRQ
 *
 * @param regs IRQ 入口保存的寄存器上下文，用于调度器进出中断上下文
 *
 * @details 以非 vcpu 上下文进入中断后，把异常入口编号 EXC_HYP_IRQ_SPx
 *          作为 CPU 本地中断号交给 vmm_host_active_irq_exec() 逐个分发
 *          当前活动的宿主中断，随后退出中断上下文。
 */
void do_irq(arch_regs_t *regs)
{
    vmm_scheduler_irq_enter(regs, FALSE);

    vmm_host_active_irq_exec(EXC_HYP_IRQ_SPx);

    vmm_scheduler_irq_exit(regs);
}

/**
 * @brief 处理 EL2 收到的 FIQ
 *
 * @param regs FIQ 入口保存的寄存器上下文，用于调度器进出中断上下文
 *
 * @details 与 do_irq() 类似，以非 vcpu 上下文进入中断后，把
 *          CPU_EXTERNAL_FIQ 作为 CPU 本地中断号交给
 *          vmm_host_active_irq_exec() 分发活动中断，再退出中断上下文。
 *          注意当前 cpu_entry.S 的 hyp_fiq 向量实际调用的是 do_bad_mode()，
 *          本处理函数尚未被向量表引用。
 */
void do_hyp_fiq(arch_regs_t *regs)
{
    vmm_scheduler_irq_enter(regs, FALSE);

    vmm_host_active_irq_exec(CPU_EXTERNAL_FIQ);

    vmm_scheduler_irq_exit(regs);
}

/**
 * @brief 每个 CPU 的中断入口初始化
 *
 * @return 固定返回 VMM_OK
 *
 * @details 把 VBAR_EL2 指向 cpu_entry.S 中定义的宿主异常向量表
 *          vectors[]，使本 CPU 后续在 EL2 产生的异常都进入该表。
 */
int __cpuinit arch_cpu_irq_setup(void)
{
    extern uint32_t vectors[];

    /* Update VBAR_EL2 to point to hypervisor vector table */
    msr_sync(vbar_el2, (virtual_addr_t)&vectors);

    return VMM_OK;
}
