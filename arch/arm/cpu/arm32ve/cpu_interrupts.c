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
 * @file cpu_interrupts.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief CPU 异常与中断处理实现
 *
 * @details 提供向量表（_start_vect）各级 C 处理入口：普通异常一律打印
 *          HSR/HPFAR/HIFAR/HDFAR 与寄存器现场后停机；Hyp 陷阱按 HSR 的
 *          EC 字段分派到具体指令模拟例程；IRQ/FIQ 转发给宿主中断框架。
 */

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
 * @brief 未定义指令异常处理入口
 *
 * @param regs 异常时刻的 ARM 寄存器现场，用于打印用户态上下文
 *
 * @details 该异常不应发生于正常运行，故打印当前 vCPU 与 HSR、HPFAR、
 *          HIFAR、HDFAR 等状态后调用 vmm_panic() 停机，不会返回。
 */
void do_undef_inst(arch_regs_t *regs)
{
    vmm_vcpu_t *vcpu = vmm_scheduler_current_vcpu();

    vmm_printf("%s: CPU%d unexpected exception\n", __func__, vmm_smp_processor_id());
    vmm_printf("%s: Current VCPU=%s HSR=0x%08x\n", __func__, (vcpu) ? vcpu->name : "(NULL)", read_hsr());
    vmm_printf("%s: HPFAR=0x%08x HIFAR=0x%08x HDFAR=0x%08x\n", __func__, read_hpfar(), read_hifar(), read_hdfar());

    cpu_vcpu_dump_user_reg(regs);

    vmm_panic("%s: please reboot ...\n", __func__);
}

/**
 * @brief 软件中断（SWI/SVC）异常处理入口
 *
 * @param regs 异常时刻的 ARM 寄存器现场，用于判断运行模式并在异常路径
 *             下打印用户态上下文
 *
 * @details 处于 Hypervisor 模式时视为主动让出 CPU，交由调度器抢占孤儿
 *          vCPU；否则属于非预期异常，打印状态后调用 vmm_panic() 停机。
 */
void do_soft_irq(arch_regs_t *regs)
{
    vmm_vcpu_t *vcpu;

    if ((regs->cpsr & CPSR_MODE_MASK) == CPSR_MODE_HYPERVISOR) {
        vmm_scheduler_preempt_orphan(regs);
        return;
    } else {
        vcpu = vmm_scheduler_current_vcpu();

        vmm_printf("%s: CPU%d unexpected exception\n", __func__, vmm_smp_processor_id());
        vmm_printf("%s: Current VCPU=%s HSR=0x%08x\n", __func__, (vcpu) ? vcpu->name : "(NULL)", read_hsr());
        vmm_printf("%s: HPFAR=0x%08x HIFAR=0x%08x HDFAR=0x%08x\n", __func__, read_hpfar(), read_hifar(), read_hdfar());

        cpu_vcpu_dump_user_reg(regs);

        vmm_panic("%s: please reboot ...\n", __func__);
    }
}

/**
 * @brief 取指预取异常（Prefetch Abort）处理入口
 *
 * @param regs 异常时刻的 ARM 寄存器现场，用于打印用户态上下文
 *
 * @details Hypervisor 自身不应产生该异常，故打印当前 vCPU 与 HSR、HPFAR、
 *          HIFAR、HDFAR 后调用 vmm_panic() 停机，不会返回。客户机引起的
 *          Stage2 取指异常由 do_hyp_trap() 处理。
 */
void do_prefetch_abort(arch_regs_t *regs)
{
    vmm_vcpu_t *vcpu = vmm_scheduler_current_vcpu();

    vmm_printf("%s: CPU%d unexpected exception\n", __func__, vmm_smp_processor_id());
    vmm_printf("%s: Current VCPU=%s HSR=0x%08x\n", __func__, (vcpu) ? vcpu->name : "(NULL)", read_hsr());
    vmm_printf("%s: HPFAR=0x%08x HIFAR=0x%08x HDFAR=0x%08x\n", __func__, read_hpfar(), read_hifar(), read_hdfar());

    cpu_vcpu_dump_user_reg(regs);

    vmm_panic("%s: please reboot ...\n", __func__);
}

/**
 * @brief 数据访问异常（Data Abort）处理入口
 *
 * @param regs 异常时刻的 ARM 寄存器现场，用于打印用户态上下文
 *
 * @details Hypervisor 自身不应产生该异常，故打印当前 vCPU 与 HSR、HPFAR、
 *          HIFAR、HDFAR 后调用 vmm_panic() 停机，不会返回。客户机引起的
 *          Stage2 数据异常由 do_hyp_trap() 处理。
 */
void do_data_abort(arch_regs_t *regs)
{
    vmm_vcpu_t *vcpu = vmm_scheduler_current_vcpu();

    vmm_printf("%s: CPU%d unexpected exception\n", __func__, vmm_smp_processor_id());
    vmm_printf("%s: Current VCPU=%s HSR=0x%08x\n", __func__, (vcpu) ? vcpu->name : "(NULL)", read_hsr());
    vmm_printf("%s: HPFAR=0x%08x HIFAR=0x%08x HDFAR=0x%08x\n", __func__, read_hpfar(), read_hifar(), read_hdfar());

    cpu_vcpu_dump_user_reg(regs);

    vmm_panic("%s: please reboot ...\n", __func__);
}

/**
 * @brief Hyp 陷阱（Hyp Trap）统一处理入口
 *
 * @param regs 陷入 Hyp 模式时的 ARM 寄存器现场，用于判断运行模式，并
 *             传递给各指令模拟例程读写
 *
 * @details 读取 HSR 并拆分出 EC、IL、ISS 三个字段，按 EC 分派到对应的
 *          客户机指令模拟或 Stage2 异常处理例程；客户机异常还会由 HPFAR
 *          与 HIFAR/HDFAR 拼出引发异常的最终物理地址。进入分派前后分别
 *          调用 vmm_scheduler_irq_enter() 与 vmm_scheduler_irq_exit()。
 *          若模拟返回失败则打印异常信息并停止该 vCPU（已停止的除外）；
 *          Hypervisor 自身模式下的陷阱视为致命错误直接停机。
 */
void do_hyp_trap(arch_regs_t *regs)
{
    int             rc = VMM_OK;
    uint32_t        hsr, ec, il, iss;
    virtual_addr_t  far;
    physical_addr_t fipa = 0;
    vmm_vcpu_t     *vcpu;

    hsr  = read_hsr();
    ec   = (hsr & HSR_EC_MASK) >> HSR_EC_SHIFT;
    il   = (hsr & HSR_IL_MASK) >> HSR_IL_SHIFT;
    iss  = (hsr & HSR_ISS_MASK) >> HSR_ISS_SHIFT;

    vcpu = vmm_scheduler_current_vcpu();

    /* We dont expect any faults from hypervisor code itself
     * so, any trap we get from hypervisor mode means something
     * unexpected has occured.
     */
    if ((regs->cpsr & CPSR_MODE_MASK) == CPSR_MODE_HYPERVISOR) {
        vmm_printf("%s: CPU%d unexpected exception\n", __func__, vmm_smp_processor_id());
        vmm_printf("%s: Current VCPU=%s HSR=0x%08x\n", __func__, (vcpu) ? vcpu->name : "(NULL)", read_hsr());
        vmm_printf("%s: HPFAR=0x%08x HIFAR=0x%08x HDFAR=0x%08x\n", __func__, read_hpfar(), read_hifar(), read_hdfar());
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

        case EC_TRAP_MCR_MRC_CP15:
            /* MCR/MRC CP15 emulation */
            rc = cpu_vcpu_emulate_mcr_mrc_cp15(vcpu, regs, il, iss);
            break;

        case EC_TRAP_MCRR_MRRC_CP15:
            /* MCRR/MRRC CP15 emulation */
            rc = cpu_vcpu_emulate_mcrr_mrrc_cp15(vcpu, regs, il, iss);
            break;

        case EC_TRAP_MCR_MRC_CP14:
            /* MCR/MRC CP14 emulation */
            rc = cpu_vcpu_emulate_mcr_mrc_cp14(vcpu, regs, il, iss);
            break;

        case EC_TRAP_LDC_STC_CP14:
            /* LDC/STC CP14 emulation */
            rc = cpu_vcpu_emulate_ldc_stc_cp14(vcpu, regs, il, iss);
            break;

        case EC_TRAP_CP0_TO_CP13:
            /* CP0 to CP13 emulation */
            rc = cpu_vcpu_emulate_cp0_cp13(vcpu, regs, il, iss);
            break;

        case EC_TRAP_VMRS:
            /* MRC (or VMRS) to CP10 for MVFR0, MVFR1 or FPSID */
            rc = cpu_vcpu_emulate_vmrs(vcpu, regs, il, iss);
            break;

        case EC_TRAP_JAZELLE:
            /* Jazelle emulation */
            rc = cpu_vcpu_emulate_jazelle(vcpu, regs, il, iss);
            break;

        case EC_TRAP_BXJ:
            /* BXJ emulation */
            rc = cpu_vcpu_emulate_bxj(vcpu, regs, il, iss);
            break;

        case EC_TRAP_MRRC_CP14:
            /* MRRC to CP14 emulation */
            rc = cpu_vcpu_emulate_mrrc_cp14(vcpu, regs, il, iss);
            break;

        case EC_TRAP_SVC:
            /* We dont expect to get this trap so error */
            rc = VMM_ERR_FAIL;
            break;

        case EC_TRAP_HVC:
            /* Hypercall or HVC emulation */
            rc = cpu_vcpu_emulate_hvc(vcpu, regs, il, iss);
            break;

        case EC_TRAP_SMC:
            /* System Monitor Call or SMC emulation */
            rc = cpu_vcpu_emulate_smc(vcpu, regs, il, iss);
            break;

        case EC_TRAP_STAGE2_INST_ABORT:
            /* Stage2 instruction abort */
            far  = read_hifar();
            fipa = (read_hpfar() & HPFAR_FIPA_MASK) >> HPFAR_FIPA_SHIFT;
            fipa = fipa << HPFAR_FIPA_PAGE_SHIFT;
            fipa = fipa | (far & HPFAR_FIPA_PAGE_MASK);
            rc   = cpu_vcpu_inst_abort(vcpu, regs, il, iss, far, fipa);
            break;

        case EC_TRAP_STAGE1_INST_ABORT:
            /* We dont expect to get this trap so error */
            rc = VMM_ERR_FAIL;
            break;

        case EC_TRAP_STAGE2_DATA_ABORT:
            /* Stage2 data abort */
            far  = read_hdfar();
            fipa = (read_hpfar() & HPFAR_FIPA_MASK) >> HPFAR_FIPA_SHIFT;
            fipa = fipa << HPFAR_FIPA_PAGE_SHIFT;
            fipa = fipa | (far & HPFAR_FIPA_PAGE_MASK);
            rc   = cpu_vcpu_data_abort(vcpu, regs, il, iss, far, fipa);
            break;

        case EC_TRAP_STAGE1_DATA_ABORT:
            /* We dont expect to get this trap so error */
            rc = VMM_ERR_FAIL;
            break;

        default:
            /* Unknown EC value so error */
            rc = VMM_ERR_FAIL;
            break;
    };

    if (rc) {
        vmm_printf(
            "\n%s: ec=0x%x, il=0x%x, iss=0x%x,"
            " fipa=0x%" PRIPADDR ", error=%d\n",
            __func__, ec, il, iss, fipa, rc);

        if (vmm_manager_vcpu_get_state(vcpu) != VMM_VCPU_STATE_HALTED) {
            cpu_vcpu_halt(vcpu, regs);
        }
    }

    vmm_scheduler_irq_exit(regs);
}

/**
 * @brief 外部中断请求（IRQ）处理入口
 *
 * @param regs 中断时刻的 ARM 寄存器现场，供调度器保存与恢复中断上下文
 *
 * @details 以非虚拟中断方式进入中断上下文，执行本 CPU 的宿主外部 IRQ
 *          处理链，随后退出中断上下文。
 */
void do_irq(arch_regs_t *regs)
{
    vmm_scheduler_irq_enter(regs, FALSE);

    vmm_host_active_irq_exec(CPU_EXTERNAL_IRQ);

    vmm_scheduler_irq_exit(regs);
}

/**
 * @brief 快速中断请求（FIQ）处理入口
 *
 * @param regs 中断时刻的 ARM 寄存器现场，供调度器保存与恢复中断上下文
 *
 * @details 以非虚拟中断方式进入中断上下文，执行本 CPU 的宿主外部 FIQ
 *          处理链，随后退出中断上下文。
 */
void do_fiq(arch_regs_t *regs)
{
    vmm_scheduler_irq_enter(regs, FALSE);

    vmm_host_active_irq_exec(CPU_EXTERNAL_FIQ);

    vmm_scheduler_irq_exit(regs);
}

/**
 * @brief 初始化 Hyp 模式的异常向量表
 *
 * @return 恒返回 VMM_OK
 *
 * @details 将 HVBAR 指向 Hypervisor 自身的向量表 _start_vect，使后续
 *          陷入 Hyp 模式的异常由本文件的处理入口接手。
 */
int __cpuinit arch_cpu_irq_setup(void)
{
    extern uint32_t _start_vect[];

    /* Update HVBAR to point to hypervisor vector table */
    write_hvbar((virtual_addr_t)&_start_vect);

    return VMM_OK;
}
