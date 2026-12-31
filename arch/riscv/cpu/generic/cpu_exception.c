/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file cpu_exception.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief CPU 异常与中断处理的实现
 *
 * @details 实现从异常入口转入 hypervisor 后的分发逻辑：区分中断与
 *          同步异常，把客户机的陷入重定向到对应的处理路径，并完成
 *          中断控制器和调度器的进出登记。
 */

#include <arch_vcpu.h>
#include <cpu_hwcap.h>
#include <cpu_vcpu_helper.h>
#include <cpu_vcpu_nested.h>
#include <cpu_vcpu_sbi.h>
#include <cpu_vcpu_trap.h>
#include <vmm_error.h>
#include <vmm_host_irq.h>
#include <vmm_scheduler.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

#include <riscv_csr.h>

/**
 * @brief 抢占孤儿恢复函数的虚拟地址
 *
 * @details 用于识别抢占过程中在孤儿上下文中发生的缺页异常。
 */
static virtual_addr_t preempt_orphan_pc = (virtual_addr_t)&arch_vcpu_preempt_orphan;

/**
 * @brief 打印陷入现场并按需触发 panic
 *
 * @param vcpu 出错的虚拟 CPU，可为 NULL
 * @param regs 陷入时的寄存器上下文
 * @param scause 陷入原因
 * @param msg 错误描述
 * @param err 错误码
 * @param panic 为 TRUE 时在打印现场后触发 panic
 */
void do_error(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint64_t scause, const char *msg, int err, bool panic)
{
    uint32_t cpu = vmm_smp_processor_id();

    vmm_printf("%s: CPU%d: VCPU=%s %s (error %d)\n", __func__, cpu, (vcpu != NULL) ? vcpu->name : "(NULL)", msg, err);
    cpu_vcpu_dump_general_regs(NULL, regs);
    cpu_vcpu_dump_exception_regs(NULL, scause, csr_read(CSR_STVAL), csr_read(CSR_HTVAL), csr_read(CSR_HTINST));

    if (panic) {
        vmm_panic("%s: please reboot ...\n", __func__);
    }
}

/**
 * @brief 处理 hypervisor 侧的中断
 *
 * @param regs 中断发生时的寄存器上下文
 * @param cause 中断原因（已去掉中断标志位）
 */
void do_handle_irq(arch_regs_t *regs, uint64_t cause)
{
    int rc = VMM_OK;

    vmm_scheduler_irq_enter(regs, FALSE);

    if (cause == IRQ_VS_SOFT || cause == IRQ_VS_TIMER || cause == IRQ_VS_EXT) {
        rc = cpu_vcpu_redirect_vsirq(vmm_scheduler_current_vcpu(), regs, cause);
        goto done;
    }

    /* 注意：只处理 cause <= 0xFFFFFFFFUL 的中断，其余视为非法 */
    if (cause <= 0xFFFFFFFFUL) {
        rc = vmm_host_active_irq_exec(cause);
    } else {
        rc = VMM_ERR_INVALID;
    }

done:

    if (rc != 0) {
        do_error(vmm_scheduler_current_vcpu(), regs, cause | SCAUSE_INTERRUPT_MASK, "interrupt handling failed", rc, TRUE);
    }

    vmm_scheduler_irq_exit(regs);
}

/**
 * @brief 处理 hypervisor 侧的同步异常（陷入）
 *
 * @param regs 陷入发生时的寄存器上下文
 * @param cause 陷入原因（已去掉中断标志位）
 */
void do_handle_trap(arch_regs_t *regs, uint64_t cause)
{
    int                  rc    = VMM_OK;
    bool                 panic = TRUE;
    const char          *msg   = "trap handling failed";
    struct cpu_vcpu_trap trap;
    vmm_vcpu_t          *vcpu;

    if ((cause == CAUSE_STORE_PAGE_FAULT) && ((regs->hstatus & HSTATUS_SPV) == 0) && (regs->sepc == preempt_orphan_pc)) {
        regs->sepc += 4;
        vmm_scheduler_preempt_orphan(regs);
        return;
    }

    vmm_scheduler_irq_enter(regs, TRUE);

    vcpu = vmm_scheduler_current_vcpu();

    if ((vcpu == NULL) || !vcpu->is_normal) {
        rc  = VMM_ERR_FAIL;
        msg = "unexpected trap";
        goto done;
    }

    switch (cause) {
        case CAUSE_MISALIGNED_FETCH:
        case CAUSE_FETCH_ACCESS:
        case CAUSE_ILLEGAL_INSTRUCTION:
        case CAUSE_BREAKPOINT:
        case CAUSE_MISALIGNED_LOAD:
        case CAUSE_LOAD_ACCESS:
        case CAUSE_MISALIGNED_STORE:
        case CAUSE_STORE_ACCESS:
        case CAUSE_USER_ECALL:
        case CAUSE_FETCH_PAGE_FAULT:
        case CAUSE_LOAD_PAGE_FAULT:
        case CAUSE_STORE_PAGE_FAULT:
            msg = "general fault failed";

            if ((regs->hstatus & HSTATUS_SPV) != 0) {
                trap.sepc   = regs->sepc;
                trap.scause = cause;
                trap.stval  = csr_read(CSR_STVAL);
                trap.htval  = csr_read(CSR_HTVAL);
                trap.htinst = csr_read(CSR_HTINST);
                rc          = cpu_vcpu_general_fault(vcpu, regs, &trap);
                panic       = FALSE;
            } else {
                rc = VMM_ERR_INVALID;
            }

            break;

        case CAUSE_FETCH_GUEST_PAGE_FAULT:
        case CAUSE_LOAD_GUEST_PAGE_FAULT:
        case CAUSE_STORE_GUEST_PAGE_FAULT:
            msg = "page fault failed";

            if ((regs->hstatus & HSTATUS_SPV) != 0) {
                trap.sepc   = regs->sepc;
                trap.scause = cause;
                trap.stval  = csr_read(CSR_STVAL);
                trap.htval  = csr_read(CSR_HTVAL);
                trap.htinst = csr_read(CSR_HTINST);
                rc          = cpu_vcpu_page_fault(vcpu, regs, &trap);
                panic       = FALSE;
            } else {
                rc = VMM_ERR_INVALID;
            }

            break;

        case CAUSE_VIRTUAL_INST_FAULT:
            msg = "virtual instruction fault failed";

            if ((regs->hstatus & HSTATUS_SPV) != 0) {
                rc    = cpu_vcpu_virtual_insn_fault(vcpu, regs, csr_read(CSR_STVAL));
                panic = FALSE;
            } else {
                rc = VMM_ERR_INVALID;
            }

            break;

        case CAUSE_VIRTUAL_SUPERVISOR_ECALL:
            msg = "ecall failed";

            if ((regs->hstatus & HSTATUS_SPV) != 0) {
                rc    = cpu_vcpu_sbi_ecall(vcpu, cause, regs);
                panic = FALSE;
            } else {
                rc = VMM_ERR_INVALID;
            }

            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    };

    if (rc != 0) {
        vmm_manager_vcpu_halt(vcpu);
    } else {
        riscv_stats_private(vcpu)->trap[cause]++;
    }

done:

    if (rc != 0) {
        do_error(vcpu, regs, cause, msg, rc, panic);
    }

    vmm_scheduler_irq_exit(regs);
}

/**
 * @brief 异常入口的总分发函数
 *
 * @param regs 陷入发生时的寄存器上下文
 */
void do_handle_exception(arch_regs_t *regs)
{
    uint64_t scause = csr_read(CSR_SCAUSE);

    if ((scause & SCAUSE_INTERRUPT_MASK) != 0) {
        do_handle_irq(regs, scause & ~SCAUSE_INTERRUPT_MASK);
    } else {
        do_handle_trap(regs, scause & ~SCAUSE_INTERRUPT_MASK);
    }

    cpu_vcpu_nested_take_vsirq(vmm_scheduler_current_vcpu(), regs);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










int __cpuinit arch_cpu_irq_setup(void)
{
    extern uint64_t _handle_exception[];
    extern uint64_t _handle_hyp_exception[];

    if (riscv_isa_extension_available(NULL, h)) {
        /* 更新 HEDELEG（异常委托寄存器） */
        csr_write(CSR_HEDELEG, HEDELEG_DEFAULT);

        /* 更新 HCOUNTEREN（计数器使能寄存器） */
        csr_write(CSR_HCOUNTEREN, HCOUNTEREN_DEFAULT);

        /* 在开启 hypervisor 扩展的情况下安装最终的异常处理入口 */
        csr_write(CSR_STVEC, (virtual_addr_t)&_handle_hyp_exception);
    } else {
        /* 安装最终的异常处理入口 */
        csr_write(CSR_STVEC, (virtual_addr_t)&_handle_exception);
    }

    return VMM_OK;
}
