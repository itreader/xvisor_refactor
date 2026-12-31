/**
 * Copyright (c) 2019 Anup Patel.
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
 * @file arch_irq.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V basic 测试固件的架构级中断/陷入处理
 *
 * @details 与 `arch_entry.S` 的陷入向量 `_trap_handler` 配套：向量保存
 *          完整现场后调用 `do_exec()` 做分发；`arch_irq_setup()` 是空
 *          占位（CSR 全部在 `_start` 里按 `sie` 清零 → `sip` 清零 →
 *          `sscratch`/栈 → `stvec` 指向 `_trap_handler`（direct 模式）
 *          的顺序配好）；`arch_irq_enable()/disable()` 只操作
 *          `sstatus.SIE` 总开关，各中断源在 `sie` 里的独立屏蔽位
 *          （SSIE/STIE/SEIE，见 `arch_defines.h` 的 `SIE_*`）由驱动
 *          自行设置；`arch_irq_wfi()` 封装 `wfi` 指令。
 */

#include <arch_asm.h>
#include <arch_defines.h>
#include <arch_irq.h>
#include <basic_irq.h>

/**
 * @brief 陷入分发入口：处理一次监督者陷入并决定是否挂起
 *
 * @details 由 `arch_entry.S` 的 `_trap_handler` 在保存全部 GPR 与
 *          `sepc`/`sstatus` 之后以现场帧指针调用。本函数直接读
 *          `scause` CSR（现场帧里没有该值）：最高位（
 *          `SCAUSE_INTERRUPT_MASK`）为 1 表示中断，转交
 *          `basic_irq_exec_handler()` 分发（内部完成板级 PIC 的
 *          ack/调用处理程序/eoi）；分发返回非 0（错误）则死循环挂起。
 *          最高位为 0 表示同步异常，测试固件不处理任何异常，直接
 *          死循环挂起。正常返回后调用方恢复现场并 `sret`。
 * @param[in] regs 现场快照（`struct pt_regs`），仅原样转发给中断处理
 *                 程序；本函数自身只读 `scause`，未使用其字段
 * @note 异常分支既不打印 `sepc`/`scause` 也不跳过触发指令，挂起前
 *       无任何诊断信息；`basic_irq_exec_handler()` 对未登记处理程序的
 *       中断只 ack/eoi 并返回 0，若中断源仍保持有效会再次陷入，
 *       表现为静默的重入循环。属代码现状，本批仅登记不改。
 */
void do_exec(struct pt_regs *regs)
{
    uint64_t scause = csr_read(scause);

    if (scause & SCAUSE_INTERRUPT_MASK) {
        if (basic_irq_exec_handler(regs)) {
            for (;;) {
            }
        }
    } else {
        for (;;) {
        }
    }
}

/**
 * @brief 架构级中断初始化（RISC-V 为空操作）
 *
 * @details 陷入向量与相关 CSR 已在 `_start`（`arch_entry.S`）中完成：
 *          依次 `csrw sie, zero`（屏蔽全部监督者中断源）、
 *          `csrw sip, zero`（清挂起位）、设置 `sscratch` 指向异常栈
 *          尾部、`csrw stvec, _trap_handler`（direct 模式）。本函数被
 *          `basic_irq_setup()` 在清处理程序表、初始化板级 PIC 之前
 *          调用，此处无需追加动作。
 */
void arch_irq_setup(void)
{
    /*
     * Nothing to do here.
     */
}

/**
 * @brief 打开监督者中断总开关
 *
 * @details 经 `csr_set` 把 `sstatus` 的 `SR_SIE`（bit 1）置位。只有
 *          该位与 `sie` 中对应源位（如定时器的 `SIE_STIE`）同时为 1，
 *          相应中断才会被 CPU 响应。
 */
void arch_irq_enable(void)
{
    csr_set(sstatus, SR_SIE);
}

/**
 * @brief 关闭监督者中断总开关
 *
 * @details 经 `csr_clear` 清除 `sstatus.SIE`；`sie` 中各源的屏蔽位
 *          与 `sip` 挂起状态不受影响，重新打开后挂起的中断仍会送达。
 */
void arch_irq_disable(void)
{
    csr_clear(sstatus, SR_SIE);
}

/**
 * @brief 让当前 hart 等待中断（执行 `wfi` 指令）
 *
 * @details 封装 `arch_asm.h` 的 `wfi()` 宏（带 `"memory"` clobber 的
 *          `asm volatile`），供 `basic_irq_wfi()` 转发使用；Xvisor
 *          hypervisor 把监督者态的 `wfi` 陷入并让虚拟 CPU 进入
 *          INTERRUPTIBLE 状态，被注入中断（如定时器 STI）后恢复。
 * @note 按特权规范，若 `sstatus.SIE` 为 0 且无可响应中断，实现可将
 *       `wfi` 视为 NOP 立即返回；调用方应先 `arch_irq_enable()` 或
 *       自备唤醒条件。属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void arch_irq_wfi(void)
{
    wfi();
}
