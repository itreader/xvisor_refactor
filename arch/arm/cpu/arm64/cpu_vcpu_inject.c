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
 * @file cpu_vcpu_inject.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Source file for VCPU exception injection
 */

#include <cpu_inline_asm.h>
#include <cpu_vcpu_helper.h>
#include <cpu_vcpu_inject.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_host_address_space.h>
#include <vmm_scheduler.h>
#include <vmm_stdio.h>

/**
 * @brief 向以 AArch32 模式运行的虚拟 CPU 注入未定义指令异常
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 的架构寄存器（更新其 pstate 与 pc）
 *
 * @details 依据 SCTLR_EL1 计算新 CPSR：切换到 Undefined 模式并屏蔽 IRQ，
 *          按 SCTLR.TE/EE 保留 Thumb/大端状态；把旧 CPSR 写入 Undefined 模式
 *          的 SPSR，把该模式的 LR 设为异常指令地址（按 Thumb 状态回退 2/4
 *          字节）；再按 SCTLR.V 选择高向量地址或 VBAR_EL1 作为新的 PC。
 * @return 固定返回 VMM_OK
 */
static int __cpu_vcpu_inject_und32(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    uint32_t old_cpsr, new_cpsr, sctlr;

    /* Retrive current SCTLR */
    sctlr    = mrs(sctlr_el1);

    /* Compute CPSR changes */
    old_cpsr = new_cpsr = regs->pstate & 0xFFFFFFFFULL;
    new_cpsr &= ~CPSR_MODE_MASK;
    new_cpsr |= (CPSR_MODE_UNDEFINED | CPSR_IRQ_DISABLED);
    new_cpsr &= ~(CPSR_IT2_MASK | CPSR_IT1_MASK | CPSR_JAZZLE_ENABLED | CPSR_BE_ENABLED | CPSR_THUMB_ENABLED);

    if (sctlr & SCTLR_TE_MASK) {
        new_cpsr |= CPSR_THUMB_ENABLED;
    }

    if (sctlr & SCTLR_EE_MASK) {
        new_cpsr |= CPSR_BE_ENABLED;
    }

    /* Update CPSR, SPSR, LR and PC */
    cpu_vcpu_spsr32_update(vcpu, CPSR_MODE_UNDEFINED, old_cpsr);
    cpu_vcpu_regmode32_write(regs, CPSR_MODE_UNDEFINED, 14, regs->pc - ((old_cpsr & CPSR_THUMB_ENABLED) ? 2 : 4));

    if (sctlr & SCTLR_V_MASK) {
        regs->pc = CPU_IRQ_HIGHVEC_BASE;
    } else {
        regs->pc = mrs(vbar_el1);
    }

    regs->pc = regs->pc & 0xFFFFFFFFULL;
    regs->pc += 4;
    regs->pstate &= ~0xFFFFFFFFULL;
    regs->pstate |= (uint64_t)new_cpsr;

    return VMM_OK;
}

#define EL1_EXCEPT_SYNC_OFFSET 0x200

/**
 * @brief 向以 AArch64 模式运行的虚拟 CPU 注入未定义指令异常
 *
 * @param vcpu 目标虚拟 CPU（未使用，系统寄存器直接作用于当前 CPU）
 * @param regs 虚拟 CPU 的架构寄存器（更新其 pstate 与 pc）
 *
 * @details 把旧 PSTATE 存入 SPSR_EL1、当前 PC 存入 ELR_EL1；将 PSTATE 设为
 *          EL1h 并屏蔽异步 Abort/FIQ/IRQ/调试异常；PC 指向 VBAR_EL1 +
 *          同步异常偏移（0x200）；ESR_EL1 的 EC 置为未知异常类，IL 位从
 *          ESR_EL2 透传。
 * @return 固定返回 VMM_OK
 */
static int __cpu_vcpu_inject_und64(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    uint32_t esr;

    /* Save old PSTATE to SPSR_EL1 */
    msr(spsr_el1, regs->pstate);

    /* Save current PC to ELR_EL1 */
    msr(elr_el1, regs->pc);

    /* Update PSTATE */
    regs->pstate = (PSR_MODE64_EL1h | PSR_ASYNC_ABORT_DISABLED | PSR_FIQ_DISABLED | PSR_IRQ_DISABLED | PSR_MODE64_DEBUG_DISABLED);

    /* Update PC */
    regs->pc     = mrs(vbar_el1) + EL1_EXCEPT_SYNC_OFFSET;

    /* Update ESR_EL1 */
    esr          = (EC_UNKNOWN << ESR_EC_SHIFT);

    if (mrs(esr_el2) & ESR_IL_MASK) {
        esr |= ESR_IL_MASK;
    }

    msr(esr_el1, esr);

    return VMM_OK;
}

/**
 * @brief 向以 AArch32 模式运行的虚拟 CPU 注入预取/数据中止异常
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 的架构寄存器（更新其 pstate 与 pc）
 * @param is_pabt 为 TRUE 表示预取中止（Prefetch Abort），否则为数据中止
 * @param addr 触发中止的访存地址（写入 FAR_EL1 的对应半边）
 *
 * @details 依据 SCTLR_EL1 计算新 CPSR：切换到 Abort 模式并屏蔽异步 Abort 与
 *          IRQ，按 SCTLR.TE/EE 保留 Thumb/大端状态；旧 CPSR 写入 Abort 模式
 *          SPSR，该模式 LR 设为异常指令地址（Thumb 状态回退 4 字节否则不回退）；
 *          PC 按 SCTLR.V 选择向量基址，预取中止加 12、数据中止加 16。
 *          再按 TCR_EL1 最高位区分 LPAE/传统 MMU 写手中止状态：LPAE 写
 *          （1 << 9）| 0x34，否则写 0x14；预取中止把 addr 存入 FAR_EL1 高
 *          32 位并更新 IFSR，数据中止把 addr 存入低 32 位并更新 DFSR。
 * @return 固定返回 VMM_OK
 */
static int __cpu_vcpu_inject_abt32(vmm_vcpu_t *vcpu, arch_regs_t *regs, bool is_pabt, virtual_addr_t addr)
{
    uint64_t far;
    uint32_t old_cpsr, new_cpsr, sctlr, ttbcr;

    /* Retrive current SCTLR */
    sctlr    = mrs(sctlr_el1);

    /* Compute CPSR changes */
    old_cpsr = new_cpsr = regs->pstate & 0xFFFFFFFFULL;
    new_cpsr &= ~CPSR_MODE_MASK;
    new_cpsr |= (CPSR_MODE_ABORT | CPSR_ASYNC_ABORT_DISABLED | CPSR_IRQ_DISABLED);
    new_cpsr &= ~(CPSR_IT2_MASK | CPSR_IT1_MASK | CPSR_JAZZLE_ENABLED | CPSR_BE_ENABLED | CPSR_THUMB_ENABLED);

    if (sctlr & SCTLR_TE_MASK) {
        new_cpsr |= CPSR_THUMB_ENABLED;
    }

    if (sctlr & SCTLR_EE_MASK) {
        new_cpsr |= CPSR_BE_ENABLED;
    }

    /* Update CPSR, SPSR, LR and PC */
    cpu_vcpu_spsr32_update(vcpu, CPSR_MODE_ABORT, old_cpsr);
    cpu_vcpu_regmode32_write(regs, CPSR_MODE_ABORT, 14, regs->pc - ((old_cpsr & CPSR_THUMB_ENABLED) ? 4 : 0));

    if (sctlr & SCTLR_V_MASK) {
        regs->pc = CPU_IRQ_HIGHVEC_BASE;
    } else {
        regs->pc = mrs(vbar_el1);
    }

    regs->pc = regs->pc & 0xFFFFFFFFULL;
    regs->pc += (is_pabt) ? 12 : 16;
    regs->pstate &= ~0xFFFFFFFFULL;
    regs->pstate |= (uint64_t)new_cpsr;

    /* Update abort registers */
    ttbcr = mrs(tcr_el1) & 0xFFFFFFFFULL;

    if (is_pabt) {
        /* Set IFAR and IFSR */
        far = mrs(far_el1) & 0xFFFFFFFFULL;
        far |= (addr << 32) & 0xFFFFFFFF00000000ULL;
        msr(far_el1, far);

        if (ttbcr >> 31) { /* LPAE MMU */
            msr(ifsr32_el2, (1 << 9) | 0x34);
        } else {           /* Legacy ARMv6 MMU */
            msr(ifsr32_el2, 0x14);
        }
    } else {
        /* Set DFAR and DFSR */
        far = mrs(far_el1) & 0xFFFFFFFF00000000ULL;
        far |= addr & 0xFFFFFFFFULL;
        msr(far_el1, far);

        if (ttbcr >> 31) { /* LPAE MMU */
            msr(esr_el1, (1 << 9) | 0x34);
        } else {           /* Legacy ARMv6 MMU */
            msr(esr_el1, 0x14);
        }
    }

    return VMM_OK;
}

/**
 * @brief 向以 AArch64 模式运行的虚拟 CPU 注入预取/数据中止异常
 *
 * @param vcpu 目标虚拟 CPU（未使用，系统寄存器直接作用于当前 CPU）
 * @param regs 虚拟 CPU 的架构寄存器（更新其 pstate 与 pc）
 * @param is_pabt 为 TRUE 表示指令中止（预取中止），否则为数据中止
 * @param addr 触发中止的访存地址（写入 FAR_EL1）
 *
 * @details 把旧 PSTATE 存入 SPSR_EL1、当前 PC 存入 ELR_EL1；将 PSTATE 设为
 *          EL1h 并屏蔽异步 Abort/FIQ/IRQ/调试异常；PC 指向 VBAR_EL1 +
 *          同步异常偏移（0x200）；FAR_EL1 写入 addr。ESR_EL1 的 EC 按客户
 *          当前状态选择：AArch32 或 EL0t 时取指令/数据中止陷阱类
 *          （EC_TRAP_LWREL_*，表示捕获的是客户用户态），否则取当前异常级
 *          中止类（EC_CUREL_*），故障状态码固定为外部同步中止，IL 位从
 *          ESR_EL2 透传。
 * @return 固定返回 VMM_OK
 */
static int __cpu_vcpu_inject_abt64(vmm_vcpu_t *vcpu, arch_regs_t *regs, bool is_pabt, virtual_addr_t addr)
{
    uint32_t esr, old_pstate;
    bool     is_aarch32 = (regs->pstate & PSR_MODE32) ? TRUE : FALSE;

    /* Save old PSTATE to SPSR_EL1 */
    old_pstate          = regs->pstate;
    msr(spsr_el1, old_pstate);

    /* Save current PC to ELR_EL1 */
    msr(elr_el1, regs->pc);

    /* Update PSTATE */
    regs->pstate = (PSR_MODE64_EL1h | PSR_ASYNC_ABORT_DISABLED | PSR_FIQ_DISABLED | PSR_IRQ_DISABLED | PSR_MODE64_DEBUG_DISABLED);

    /* Update PC */
    regs->pc     = mrs(vbar_el1) + EL1_EXCEPT_SYNC_OFFSET;

    /* Update FAR_EL1 */
    msr(far_el1, addr);

    /* Update ESR_EL1
     * NOTE: The guest runs in AArch64 mode when in EL1. If we get
     * an AArch32 fault or AArch64 EL0t fault then we have trapped
     * guest user space.
     */
    esr = 0;

    if (is_aarch32 || (old_pstate & PSR_MODE64_MASK) == PSR_MODE64_EL0t) {
        if (is_pabt) {
            esr |= (EC_TRAP_LWREL_INST_ABORT << ESR_EC_SHIFT);
        } else {
            esr |= (EC_TRAP_LWREL_DATA_ABORT << ESR_EC_SHIFT);
        }
    } else {
        if (is_pabt) {
            esr |= (EC_CUREL_INST_ABORT << ESR_EC_SHIFT);
        } else {
            esr |= (EC_CUREL_DATA_ABORT << ESR_EC_SHIFT);
        }
    }

    esr |= FSC_SYNC_EXTERNAL_ABORT;

    if (mrs(esr_el2) & ESR_IL_MASK) {
        esr |= ESR_IL_MASK;
    }

    msr(esr_el1, esr);

    return VMM_OK;
}

/**
 * @brief 向虚拟 CPU 注入未定义指令异常
 *
 * @param vcpu 目标虚拟 CPU（必须是当前调度的虚拟 CPU，否则触发 panic）
 * @param regs 虚拟 CPU 的架构寄存器
 *
 * @details 按 HCR_EL2.RW 判断客户运行模式：AArch64 走 64 位注入路径，
 *          AArch32 走 32 位注入路径。
 * @return 参数为空返回 VMM_ERR_FAIL，否则返回底层注入结果（VMM_OK）
 */
int cpu_vcpu_inject_undef(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    /* Sanity checks */
    if (!vcpu || !regs) {
        return VMM_ERR_FAIL;
    }

    if (vcpu != vmm_scheduler_current_vcpu()) {
        /* This function should only be called for current VCPU */
        vmm_panic("%s not called for current vcpu\n", __func__);
    }

    if (arm_private(vcpu)->hcr & HCR_RW_MASK) {
        return __cpu_vcpu_inject_und64(vcpu, regs);
    } else {
        return __cpu_vcpu_inject_und32(vcpu, regs);
    }
}

/**
 * @brief 向虚拟 CPU 注入预取中止（指令中止）异常
 *
 * @param vcpu 目标虚拟 CPU（必须是当前调度的虚拟 CPU，否则触发 panic）
 * @param regs 虚拟 CPU 的架构寄存器（中止地址取其 pc）
 *
 * @details 以 regs->pc 作为中止地址，按 HCR_EL2.RW 选择 64 位或 32 位
 *          中止注入路径，并以预取中止（is_pabt = TRUE）注入。
 * @return 参数为空返回 VMM_ERR_FAIL，否则返回底层注入结果（VMM_OK）
 */
int cpu_vcpu_inject_pabt(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    /* Sanity checks */
    if (!vcpu || !regs) {
        return VMM_ERR_FAIL;
    }

    if (vcpu != vmm_scheduler_current_vcpu()) {
        /* This function should only be called for current VCPU */
        vmm_panic("%s not called for current vcpu\n", __func__);
    }

    if (arm_private(vcpu)->hcr & HCR_RW_MASK) {
        return __cpu_vcpu_inject_abt64(vcpu, regs, TRUE, regs->pc);
    } else {
        return __cpu_vcpu_inject_abt32(vcpu, regs, TRUE, regs->pc);
    }
}

/**
 * @brief 向虚拟 CPU 注入数据中止异常
 *
 * @param vcpu 目标虚拟 CPU（必须是当前调度的虚拟 CPU，否则触发 panic）
 * @param regs 虚拟 CPU 的架构寄存器
 * @param addr 触发数据中止的访存地址
 *
 * @details 按 HCR_EL2.RW 选择 64 位或 32 位中止注入路径，并以数据中止
 *          （is_pabt = FALSE）注入 addr。
 * @return 参数为空返回 VMM_ERR_FAIL，否则返回底层注入结果（VMM_OK）
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int cpu_vcpu_inject_dabt(vmm_vcpu_t *vcpu, arch_regs_t *regs, virtual_addr_t addr)
{
    /* Sanity checks */
    if (!vcpu || !regs) {
        return VMM_ERR_FAIL;
    }

    if (vcpu != vmm_scheduler_current_vcpu()) {
        /* This function should only be called for current VCPU */
        vmm_panic("%s not called for current vcpu\n", __func__);
    }

    if (arm_private(vcpu)->hcr & HCR_RW_MASK) {
        return __cpu_vcpu_inject_abt64(vcpu, regs, FALSE, addr);
    } else {
        return __cpu_vcpu_inject_abt32(vcpu, regs, FALSE, addr);
    }
}
