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
 * @brief Source file of VCPU exception injection
 */

#include <cpu_inline_asm.h>
#include <cpu_vcpu_helper.h>
#include <cpu_vcpu_inject.h>
#include <vmm_error.h>
#include <vmm_scheduler.h>
#include <vmm_stdio.h>

/**
 * @brief 向虚拟 CPU 注入未定义指令（Undefined Instruction）异常
 *
 * @param vcpu 虚拟 CPU 指针
 * @param regs 虚拟 CPU 当前寄存器组
 * @return 成功返回 VMM_OK；参数为空返回 VMM_ERR_FAIL
 *
 * @details 切到 UND 模式并关闭 IRQ/异步中止：保存旧 CPSR 到 SPSR_und，
 *          按 THUMB 位把 LR_und 设为 pc-2 或 pc-4，再依据 SCTLR.V/TE/EE 位
 *          计算异常向量地址与新 CPSR 写回 regs。仅可对当前调度的 VCPU 调用。
 */
int cpu_vcpu_inject_undef(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    uint32_t old_cpsr, new_cpsr, sctlr;

    /* Sanity checks */
    if (!vcpu || !regs) {
        return VMM_ERR_FAIL;
    }

    if (vcpu != vmm_scheduler_current_vcpu()) {
        /* This function should only be called for current VCPU */
        vmm_panic("%s not called for current vcpu\n", __func__);
    }

    /* Retrive current SCTLR */
    sctlr    = read_sctlr();

    /* Compute CPSR changes */
    old_cpsr = new_cpsr = regs->cpsr;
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
    cpu_vcpu_spsr_update(vcpu, CPSR_MODE_UNDEFINED, old_cpsr);
    cpu_vcpu_regmode_write(vcpu, regs, CPSR_MODE_UNDEFINED, 14, regs->pc - ((old_cpsr & CPSR_THUMB_ENABLED) ? 2 : 4));

    if (sctlr & SCTLR_V_MASK) {
        regs->pc = CPU_IRQ_HIGHVEC_BASE;
    } else {
        regs->pc = read_vbar();
    }

    regs->pc += 4;
    regs->cpsr = new_cpsr;

    return VMM_OK;
}

/**
 * @brief 向虚拟 CPU 注入预取/数据中止（Abort）异常的公共实现
 *
 * @param vcpu 虚拟 CPU 指针
 * @param regs 虚拟 CPU 当前寄存器组
 * @param is_pabt 为 TRUE 注入预取中止（PABT），FALSE 注入数据中止（DABT）
 * @param addr 触发中止的访问地址，写入 FAR
 * @return 成功返回 VMM_OK；参数为空返回 VMM_ERR_FAIL
 *
 * @details 切到 Abort 模式并关闭异步中止与 IRQ；LR_abt 按 THUMB 位设为
 *          pc-4 或 pc，PC 指向中止向量（PABT 偏移 12、DABT 偏移 16）。
 *          依据 TTBCR 第 31 位（LPAE/EAE）选择 LPAE 或 Legacy ARMv6 格式填写
 *          IFAR/IFSR 或 DFAR/DFSR（translation fault）。仅可对当前 VCPU 调用。
 */
static int __cpu_vcpu_inject_abt(vmm_vcpu_t *vcpu, arch_regs_t *regs, bool is_pabt, virtual_addr_t addr)
{
    uint32_t old_cpsr, new_cpsr, sctlr, ttbcr;

    /* Sanity checks */
    if (!vcpu || !regs) {
        return VMM_ERR_FAIL;
    }

    if (vcpu != vmm_scheduler_current_vcpu()) {
        /* This function should only be called for current VCPU */
        vmm_panic("%s not called for current vcpu\n", __func__);
    }

    /* Retrive current SCTLR */
    sctlr    = read_sctlr();

    /* Compute CPSR changes */
    old_cpsr = new_cpsr = regs->cpsr;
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
    cpu_vcpu_spsr_update(vcpu, CPSR_MODE_ABORT, old_cpsr);
    cpu_vcpu_regmode_write(vcpu, regs, CPSR_MODE_ABORT, 14, regs->pc - ((old_cpsr & CPSR_THUMB_ENABLED) ? 4 : 0));

    if (sctlr & SCTLR_V_MASK) {
        regs->pc = CPU_IRQ_HIGHVEC_BASE;
    } else {
        regs->pc = read_vbar();
    }

    regs->pc += (is_pabt) ? 12 : 16;
    regs->cpsr = new_cpsr;

    /* Update abort registers */
    ttbcr      = read_ttbcr();

    if (is_pabt) {
        /* Set IFAR and IFSR */
        write_ifar(addr);

        if (ttbcr >> 31) { /* LPAE MMU */
            write_ifsr((1 << 9) | 0x22);
        } else {           /* Legacy ARMv6 MMU */
            write_ifsr(0x2);
        }
    } else {
        /* Set DFAR and DFSR */
        write_dfar(addr);

        if (ttbcr >> 31) { /* LPAE MMU */
            write_dfsr((1 << 9) | 0x22);
        } else {           /* Legacy ARMv6 MMU */
            write_dfsr(0x2);
        }
    }

    return VMM_OK;
}

/**
 * @brief 向虚拟 CPU 注入预取中止（Prefetch Abort）异常
 *
 * @param vcpu 虚拟 CPU 指针
 * @param regs 虚拟 CPU 当前寄存器组；其 pc 作为中止地址写入 IFAR
 * @return 返回 __cpu_vcpu_inject_abt 的结果
 */
int cpu_vcpu_inject_pabt(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    return __cpu_vcpu_inject_abt(vcpu, regs, TRUE, regs->pc);
}

/**
 * @brief 向虚拟 CPU 注入数据中止（Data Abort）异常
 *
 * @param vcpu 虚拟 CPU 指针
 * @param regs 虚拟 CPU 当前寄存器组
 * @param addr 触发数据中止的访问地址，写入 DFAR
 * @return 返回 __cpu_vcpu_inject_abt 的结果
 */
int cpu_vcpu_inject_dabt(vmm_vcpu_t *vcpu, arch_regs_t *regs, virtual_addr_t addr)
{
    return __cpu_vcpu_inject_abt(vcpu, regs, FALSE, addr);
}
