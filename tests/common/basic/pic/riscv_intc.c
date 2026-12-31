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
 * @file riscv_intc.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V hart 本地中断控制器驱动，basic 测试固件的独立实现
 *
 * @details 在裸机的 basic 测试镜像中替代 hypervisor 自身的 IRQ 控制器
 *          抽象，只覆盖 S 模式的「本地中断」这一级：中断源编号就是
 *          `sip`/`sie` 的位号（软件中断 1、定时器中断 5、外部中断 9
 *          等，位宽由 `__riscv_xlen` 决定，故本地源数为 32 或 64），
 *          所以 mask/unmask 用 `csrc`/`csrs` 指令清/置 `sie` 的对应位，
 *          eoi 用 `csrc` 清 `sip` 的对应位，初始化则用 `csrw` 把
 *          `sie`/`sip` 整体写 0，中断身份则从 `scause` 读出
 *          （bit 为 XLEN-1 的中断标志 + cause 域）。RISC-V 没有任何
 *          「应答」寄存器，中断身份完全由陷入时写入的 `scause` 提供，
 *          所以 `riscv_intc_ack_irq()` 只做一次范围检查而不访问硬件。
 *          本文件不涉及 CLINT（`mtime`/`mtimecmp`/`msip`，由
 *          `timer/riscv_timer.c` 经 SBI 间接使用），也不涉及 PLIC
 *          （平台级外部中断源，MMIO 形式），二者都不在这里配置。
 */

#include <arch_asm.h>
#include <arch_defines.h>
#include <pic/riscv_intc.h>

/**
 * @brief 取得本地中断源的个数
 *
 * @details S 模式的本地中断源就是 `sie`/`sip` 两个 CSR 的可寻址位，
 *          位宽等于 XLEN，因此直接返回编译期宏 `__riscv_xlen`，
 *          不访问任何 CSR。
 *
 * @return 本地中断源个数：RV32 为 32，RV64 为 64
 * @note 返回的是 CSR 位宽而非「实际实现了几个源」。RISC-V 只定义了
 *       少数几个 S 级编号（1 软件、5 定时器、9 外部等），其余编号
 *       在本函数看来同样「存在」。属代码现状，本批仅登记不改。
 */
uint32_t riscv_intc_nr_irqs(void)
{
    return __riscv_xlen;
}

/**
 * @brief 从 `scause` 读出当前正在处理的中断编号
 *
 * @details 读 `scause` CSR：最高位（RV32 为 bit 31、RV64 为 bit 63，
 *          即 `SCAUSE_INTERRUPT_MASK`）为 1 表示这是一次中断而非异常，
 *          此时返回低位 cause 域（`SCAUSE_CAUSE_MASK`）作为中断编号；
 *          该编号与 `sie`/`sip` 的位号一致。读 CSR 不产生任何清除副作用。
 *
 * @return 中断编号；若 `scause` 表明本次陷入是异常（最高位为 0）则
 *         返回 -1，而本函数返回类型是 `uint32_t`，调用方实际拿到
 *         `0xFFFFFFFF`
 * @note RV64 下 cause 域为 63 位，返回时被截断为 32 位；有效中断编号
 *       不会超过 63，故当前不丢信息，但类型上并不安全。
 *       属代码现状，本批仅登记不改。
 * @note 用 -1 作哨兵值却配无符号返回类型，与 `riscv_intc_nr_irqs()`
 *       返回的 32/64 之间没有统一的「无效编号」约定，调用方必须自行
 *       判断哨兵值。属代码现状，本批仅登记不改。
 */
uint32_t riscv_intc_active_irq(void)
{
    uint64_t scause = csr_read(scause);

    if (scause & SCAUSE_INTERRUPT_MASK) {
        return scause & SCAUSE_CAUSE_MASK;
    }

    return -1;
}

/**
 * @brief 应答一个本地中断（无硬件动作，仅做编号校验）
 *
 * @param[in] irq 待应答的中断编号，合法范围 0 到 `__riscv_xlen - 1`
 *
 * @details RISC-V 的 S 级中断没有「应答」这一步：陷入时中断身份由
 *          `scause` 直接给出，挂起状态留在 `sip` 里，所以本函数只把
 *          `irq` 与 XLEN 比较，完全不读写任何 CSR。
 *
 * @return 0 表示编号合法；`irq` 不小于 `__riscv_xlen` 时返回 -1
 * @note 校验的是 CSR 位宽而不是「已定义的中断源」，因此传入 2、7 等
 *       未定义编号同样被判为合法。属代码现状，本批仅登记不改。
 */
int riscv_intc_ack_irq(uint32_t irq)
{
    if (irq >= __riscv_xlen) {
        return -1;
    }

    return 0;
}

/**
 * @brief 结束一个本地中断（清 `sip` 中对应的挂起位）
 *
 * @param[in] irq 待结束的中断编号，合法范围 0 到 `__riscv_xlen - 1`
 *
 * @details 先做与 `riscv_intc_ack_irq()` 相同的编号校验，随后
 *          `csr_clear(sip, 1UL << irq)` 用一条 `csrc` 将 `sip` 的第
 *          `irq` 位清零，即撤销该本地中断的挂起状态。
 *
 * @return 0 表示成功；`irq` 不小于 `__riscv_xlen` 时返回 -1
 * @note 按特权规范，S 模式可写的 `sip` 位只有软件中断挂起位（SSIP，
 *       编号 1）；定时器（5）与外部（9）等挂起位由 CLINT/PLIC 或更高
 *       特权级驱动，对它们写 0 不生效，因此对定时器/外部中断而言本
 *       函数只是空操作——这类中断需要由设备侧（或固件）撤销挂起，
 *       否则返回后会立刻重入。属代码现状，本批仅登记不改。
 */
int riscv_intc_eoi_irq(uint32_t irq)
{
    if (irq >= __riscv_xlen) {
        return -1;
    }

    csr_clear(sip, (1UL << irq));
    return 0;
}

/**
 * @brief 屏蔽一个本地中断源（清 `sie` 的对应位）
 *
 * @param[in] irq 中断编号，合法范围 0 到 `__riscv_xlen - 1`
 *
 * @details 校验编号后用 `csr_clear(sie, 1UL << irq)`（一条 `csrc`）
 *          清掉 `sie` 中该源的使能位，使该中断不再触发陷入。
 *          只操作 `sie`，不改 `sip` 的挂起状态，也不动 `sstatus.SIE`
 *          这个总开关（后者由 `arch_irq_disable()` 负责）。
 *
 * @return 0 表示成功；`irq` 不小于 `__riscv_xlen` 时返回 -1
 * @note `1UL << irq` 在 RV32 下是 32 位无符号移位，配合上面的编号校验
 *       不会越界。`sie` 是每 hart 各自的 CSR，故本函数只影响执行它的
 *       那个 hart，不会屏蔽其他核上的同名中断源。
 */
int riscv_intc_mask(uint32_t irq)
{
    if (irq >= __riscv_xlen) {
        return -1;
    }

    csr_clear(sie, (1UL << irq));
    return 0;
}

/**
 * @brief 解除屏蔽一个本地中断源（置 `sie` 的对应位）
 *
 * @param[in] irq 中断编号，合法范围 0 到 `__riscv_xlen - 1`
 *
 * @details 与 `riscv_intc_mask()` 相反：校验编号后用
 *          `csr_set(sie, 1UL << irq)`（一条 `csrs`）置位 `sie` 中该源
 *          的使能位，使其中断可以触发陷入。置位是原子读-改-写，
 *          不会影响 `sie` 的其他位；本函数同样不清 `sip`，因此若此前
 *          已有挂起，使能后可能立刻进入中断。
 *
 * @return 0 表示成功；`irq` 不小于 `__riscv_xlen` 时返回 -1
 */
int riscv_intc_unmask(uint32_t irq)
{
    if (irq >= __riscv_xlen) {
        return -1;
    }

    csr_set(sie, (1UL << irq));
    return 0;
}

/**
 * @brief 初始化本 hart 的 S 级本地中断控制器
 *
 * @details 两条 `csrw`：`csr_write(sie, 0)` 关掉所有本地中断使能，
 *          `csr_write(sip, 0)` 尝试清除所有挂起位。之后必须由调用方
 *          逐个 `riscv_intc_unmask()`（或由 `riscv_timer_enable()`
 *          直接置 `sie.STIE`）重新打开所需的中断源。
 *          本函数不涉及 PLIC 的优先级/阈值/上下文寄存器，也不涉及
 *          CLINT，更不会动 `sstatus.SIE` 总开关。
 *
 * @return 恒为 0，不报告任何失败
 * @note 写 `sip` 为 0 实际只能清掉软件中断挂起位（SSIP）；定时器与
 *       外部中断的挂起位为只读，该写入不生效。属代码现状，本批仅登记不改。
 * @note 会连带关闭 `sie.STIE`，因此若在不该关闭定时器的时机调用本函数，
 *       `timer/riscv_timer.c` 的周期事件会一起停止。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int riscv_intc_init(void)
{
    csr_write(sie, 0);
    csr_write(sip, 0);
    return 0;
}
