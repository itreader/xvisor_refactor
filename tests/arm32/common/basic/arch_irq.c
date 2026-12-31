/**
 * Copyright (c) 2010 Anup Patel.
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
 * @brief ARM32 版 basic 测试固件的中断向量入口与 CPU 中断开关
 *
 * @details 三类内容：
 *          一是异常向量 C 入口（`do_undefined_instruction()`、
 *          `do_software_interrupt()`、`do_prefetch_abort()`、
 *          `do_data_abort()`、`do_not_used()`、`do_irq()`、`do_fiq()`），
 *          由 `arch_entry_v*.S` 里 `_start_vect` 的向量表跳入，形参是
 *          汇编存栈后的 `struct pt_regs`；未实现的入口函数体为空，
 *          软件中断与取指/数据异常转发给当前 MMU 版本文件
 *          （`arch_mmu_v5.c` / `arch_mmu_v6.c` / `arch_mmu_v7.c`）里的
 *          `arm_mmu_*()`，普通 IRQ 交给公共的 `basic_irq_exec_handler()`。
 *          二是 `arch_irq_setup()`：把链接期生成的向量表搬到 0x0，
 *          或在实现 Security Extensions 时改写 `VBAR`。
 *          三是按 `ARM_ARCH_v5` / `ARM_ARCH_v6` / 其它（v7 及以上）
 *          三选一编译的 `arch_irq_enable()`、`arch_irq_disable()`、
 *          `arch_irq_wfi()`。
 */

#include <arch_irq.h>
#include <basic_irq.h>


/**
 * @brief 向量表槽位数，同时是数据字区相对指令字区的偏移量
 *
 * @details `arch_irq_setup()` 用它把 `_start_vect` 的前 8 个字当作
 *          跳转指令、第 9 个字起当作对应的数据字复制，也用作校验循环
 *          的边界。
 */
#define CPU_IRQ_NR             8


/** @name ARM32 异常编号（与向量表槽位一一对应，仅作可读性用途）
 *  @{ */
#define ARM_RESET_IRQ          0    /**< 复位异常，向量表第 0 槽 */
#define ARM_UNDEF_INST_IRQ     1    /**< 未定义指令异常，向量表第 1 槽 */
#define ARM_SOFT_IRQ           2    /**< 软件中断（SWI）异常，向量表第 2 槽 */
#define ARM_PREFETCH_ABORT_IRQ 3    /**< 取指异常，向量表第 3 槽 */
#define ARM_DATA_ABORT_IRQ     4    /**< 数据访问异常，向量表第 4 槽 */
#define ARM_NOT_USED_IRQ       5    /**< 保留槽，ARMv7 起为 Hyp Trap 槽 */
#define ARM_EXTERNAL_IRQ       6    /**< 外部 IRQ 中断，向量表第 6 槽 */
#define ARM_EXTERNAL_FIQ       7    /**< 外部 FIQ 中断，向量表第 7 槽 */
/**@}*/

extern void arm_mmu_syscall(struct pt_regs *regs);
extern void arm_mmu_prefetch_abort(struct pt_regs *regs);
extern void arm_mmu_data_abort(struct pt_regs *regs);

/**
 * @brief 未定义指令异常的 C 入口（未实现）
 *
 * @details 向量表第 1 槽在汇编保存现场后跳到这里。函数体为空，
 *  *          返回后由汇编出口恢复现场并继续执行，即该异常被静默忽略。
 *  * @param[in] regs 汇编保存的异常现场，本函数未使用
 *  * @note 空实现既不上报也不修正 PC，异常之后指令序列照常前进。
 *  *       属代码现状，本批仅登记不改。
 */
void do_undefined_instruction(struct pt_regs *regs) {}

/**
 * @brief 软件中断（SWI）的 C 入口，转发给当前 MMU 版本的系统模拟
 *
 * @details 向量表第 2 槽跳入此处，直接调用 `arm_mmu_syscall(regs)`。
 *  *          该符号在各 `arch_mmu_v*.c` 里按架构版本分别实现，负责识别
 *  *          SWI 号并执行 hypervisor 调用模拟。本文件只声明 `extern`，
 *  *          不做参数校验。
 *  * @param[in,out] regs 汇编保存的异常现场；`arm_mmu_syscall()` 读取
 *  *                     SWI 号并按需要写回其中以模拟返回值
 */
void do_software_interrupt(struct pt_regs *regs)
{
    arm_mmu_syscall(regs);
}

/**
 * @brief 取指异常的 C 入口，转发给当前 MMU 版本的取指异常处理
 *
 * @details 向量表第 3 槽跳入此处，调用 `arm_mmu_prefetch_abort(regs)`
 *  *          （由各 `arch_mmu_v*.c` 实现；arm64 版对应 `arch_mmu.c` 的
 *  *          `arm_sync_abort()`），用于打印故障地址与寄存器现场。
 *  * @param[in] regs 汇编保存的异常现场（含 PC/LR/SPSR/CPSR 与通用寄存器）
 */
void do_prefetch_abort(struct pt_regs *regs)
{
    arm_mmu_prefetch_abort(regs);
}

/**
 * @brief 数据访问异常的 C 入口，转发给当前 MMU 版本的数据异常处理
 *
 * @details 向量表第 4 槽跳入此处，调用 `arm_mmu_data_abort(regs)`
 *  *          （由各 `arch_mmu_v*.c` 实现）。这些实现通常打印现场后进入
 *  *          死循环——basic 固件没有可恢复的异常处置策略。
 *  * @param[in] regs 汇编保存的异常现场（含数据故障地址对应的信息）
 */
void do_data_abort(struct pt_regs *regs)
{
    arm_mmu_data_abort(regs);
}

/**
 * @brief 向量表第 5 保留槽的 C 入口（未实现）
 *
 * @details ARMv5/v6 把该槽留作 reserved（ARMv7 起为 Hyp Trap），
 *  *          汇编向量表仍为它安排了跳入点，这里用空函数体占位。
 *  * @param[in] regs 汇编保存的异常现场，本函数未使用
 *  * @note 落到这里同样被静默忽略。属代码现状，本批仅登记不改。
 */
void do_not_used(struct pt_regs *regs) {}

/**
 * @brief 外部 IRQ 的 C 入口，派发已注册的测试中断处理函数
 *
 * @details 向量表第 6 槽跳入此处，调用公共层
 *  *          `basic_irq_exec_handler(uregs)`（`tests/common/basic/basic_irq.c`）
 *  *          按中断号查找并执行 `basic_irq_register()` 注册的处理函数，
 *  *          由其负责 ack 与 EOI。返回非 0 表示没有对应处理函数
 *  *          （或处理函数报错），此时进入死循环以暴露问题。
 *  * @param[in] uregs 汇编保存的中断现场，转发给具体处理函数
 *  * @note 无人处理的 IRQ 会让固件挂死而不打印任何信息，循环里也不做
 *  *       `wfi`。属代码现状，本批仅登记不改。
 */
void do_irq(struct pt_regs *uregs)
{
    if (basic_irq_exec_handler(uregs)) {
        for (;;) {
        }
    }
}

/**
 * @brief 外部 FIQ 的 C 入口（未实现）
 *
 * @details 向量表第 7 槽跳入此处；函数体为空，FIQ 被直接丢弃。
 *  *          由于 `arch_irq_enable()`（v6/v7 分支的 `cpsie if`）会把 FIQ
 *  *          一并打开，而这里不做 ack/EOI，FIQ 一旦产生就会持续重入。
 *  * @param[in] uregs 汇编保存的中断现场，本函数未使用
 *  * @note 空实现且不做任何 ack/EOI，与 `do_irq()` 的处理策略不一致。
 *  *       属代码现状，本批仅登记不改。
 */
void do_fiq(struct pt_regs *uregs) {}

/**
 * @brief 接管中断向量表：搬到低地址 0x0，或改写 `VBAR`
 *
 * @details 两条编译期分支：
 *  *          - 未实现 Security Extensions（`ARM_SECURE_EXTN_IMPLEMENTED`
 *  *            未定义）时，把 `_start_vect` 的 `CPU_IRQ_NR`（8）个指令字
 *  *            与随后同样多个数据字复制到 `vectors` 指向的地址：
 *  *            `vectors = (uint32_t *)NULL`，即异常向量表搬到 0x0
 *  *            （ARM 传统 Low Vectors 布局：0x00 起 8 个跳转指令，
 *  *            0x20 起是对应的数据字），然后逐项回读校验，
 *  *            不一致就死循环。
 *  *          - 实现了 Security Extensions 时改用 `VBAR` 机制，
 *  *            一条 `mcr p15, 0, r, c12, c0, 0` 把 `_start_vect` 的地址写入
 *  *            `VBAR`，无需复制。
 *  * @note `NULL` 分支依赖 0x0 页可写且 CPU 处于 Low Vectors 配置
 *  *       （`SCTLR.V` = 0）；若 hypervisor 已占用该页或配置为 High
 *  *       Vectors，复制结果不会生效，回读校验也可能失败并挂死。
 *  *       属代码现状，本批仅登记不改。
 *  * @note 两处挂死循环都不打印任何信息，失败时没有诊断输出；
 *  *       `vectors_data` 由 `NULL + CPU_IRQ_NR` 得到，属可疑的指针算术。
 *  *       属代码现状，本批仅登记不改。
 */
void arch_irq_setup(void)
{
    extern uint32_t _start_vect[];
#if !defined(ARM_SECURE_EXTN_IMPLEMENTED)
    int       vec;
    uint32_t *vectors      = (uint32_t *)NULL;
    uint32_t *vectors_data = vectors + CPU_IRQ_NR;

    /*
     * Loop through the vectors we're taking over, and copy the
     * vector's insn and data word.
     */
    for (vec = 0; vec < CPU_IRQ_NR; vec++) {
        vectors[vec]      = _start_vect[vec];
        vectors_data[vec] = _start_vect[vec + CPU_IRQ_NR];
    }

    /*
     * Check if vectors are set properly
     */
    for (vec = 0; vec < CPU_IRQ_NR; vec++) {
        if ((vectors[vec] != _start_vect[vec]) || (vectors_data[vec] != _start_vect[vec + CPU_IRQ_NR])) {
            /* Hang */
            for (;;) {
            }
        }
    }

#else
    /* Security extensions implemented */
    /* Write VBAR */
    asm volatile("mcr p15, 0, %0, c12, c0, 0" ::"r"(_start_vect) : "memory", "cc");
#endif
}

#if defined(ARM_ARCH_v5)

/**
 * @brief 打开 IRQ 接收（ARMv5 实现）
 *
 * @details ARMv5 没有 `cpsie`/`cpsid`，只能 `mrs` 读 CPSR、
 *  *          `bic` 清 bit7（I 位）、`msr cpsr_c` 写回低 8 位控制字段，
 *  *          从而允许响应 IRQ。内联汇编带 `"memory", "cc"` clobber
 *  *          以禁止编译器重排。
 *  * @note 临时变量声明为 `uint64_t temp`，而 `mrs`/`bic`/`msr` 在 ARM32
 *  *       下按 32 位操作：`=r` 约束把 64 位变量分配到一对寄存器，
 *  *       指令只写低半部分，高半部分是不可用值。属代码现状，
 *  *       本批仅登记不改。
 *  * @note 只清 I 位，不触碰 F 位（FIQ），与 v6/v7 分支的 `cpsie if`
 *  *       语义不同。属代码现状，本批仅登记不改。
 */
void arch_irq_enable(void)
{
    uint64_t temp;

    asm volatile("       mrs     %0, cpsr\n"
                 "       bic     %0, %0, #128\n"
                 "       msr     cpsr_c, %0"
                 : "=r"(temp)
                 :
                 : "memory", "cc");
}

/**
 * @brief 关闭 IRQ 接收（ARMv5 实现）
 *
 * @details 与 `arch_irq_enable()` 对称：`mrs` 读 CPSR、`orr` 置 bit7
 *  *          （I 位）、`msr cpsr_c` 写回，使 CPU 不再采样 IRQ；
 *  *          已经 pending 的中断留在中断控制器里。
 *  * @note 同样把 32 位的 CPSR 放进 `uint64_t` 临时变量，高 32 位无效。
 *  *       属代码现状，本批仅登记不改。
 *  * @note 调用点包括 `basic_init()` 开头（建表前先自保）与
 *  *       `basic_cmd_start_linux_fdt()` 跳转 Linux 之前，均经由
 *  *       `basic_irq_disable()`。属代码现状，本批仅登记不改。
 */
void arch_irq_disable(void)
{
    uint64_t temp;

    asm volatile("       mrs     %0, cpsr\n"
                 "       orr     %0, %0, #128\n"
                 "       msr     cpsr_c, %0"
                 : "=r"(temp)
                 :
                 : "memory", "cc");
}

/**
 * @brief 进入等待中断的低功耗状态（ARMv5 实现，附带临时关 I-Cache）
 *
 * @details ARMv5 的 WFI 需要软件配合，序列为：写 `c7, c10, 4` 排空
 *  *          写缓冲（Drain Write Buffer）；读 `c1, c0, 0` 的控制寄存器原值，
 *  *          并准备一个去掉 bit12（I 位，I-Cache 使能）的版本；`mrs`
 *  *          保存 CPSR 后用置上 bit6（F 位）的值 `msr cpsr_c` 临时屏蔽 FIQ；
 *  *          写控制寄存器关闭 I-Cache；`c7, c0, 4` 执行 Wait For Interrupt；
 *  *          醒来后先恢复控制寄存器原值（重开 I-Cache），再把 CPSR 写回
 *  *          以恢复 FIQ 状态。关闭 I-Cache 是 v5 手册对 WFI 前后缓存
 *  *          状态的要求。
 *  * @note 形参列表写作 `()` 而非 `(void)`：C 语言下这是不带原型的
 *  *       函数定义，编译器不做参数检查。属代码现状，本批仅登记不改。
 *  * @note 五个输出变量全是 `uint64_t`，与 32 位 `mrc`/`mrs` 操作宽度
 *  *       不一致，高 32 位内容未定义；`bic %2, %1, #1 << 12` 依赖汇编器
 *  *       把移位折叠成合法的可循环立即数。属代码现状，本批仅登记不改。
 *  * @note 屏蔽 FIQ 的动作在 WFI 前发生、醒来后恢复，因此期间到达的 FIQ
 *  *       被延迟而非丢弃；若 hypervisor 捕获了 `c7, c0, 4` 的协处理器
 *  *       访问，这里会改为触发异常。属代码现状，本批仅登记不改。
 */
void arch_irq_wfi()
{
    uint64_t reg_r0, reg_r1, reg_r2, reg_r3, reg_ip;

    asm volatile("       mov     %0, #0\n"
                 "       mrc     p15, 0, %1, c1, c0, 0   @ Read control register\n"
                 "       mcr     p15, 0, %0, c7, c10, 4  @ Drain write buffer\n"
                 "       bic     %2, %1, #1 << 12\n"
                 "       mrs     %3, cpsr		@ Disable FIQs while Icache\n"
                 "       orr     %4, %3, #0x00000040     @ is disabled\n"
                 "       msr     cpsr_c, %4\n"
                 "       mcr     p15, 0, %2, c1, c0, 0   @ Disable I cache\n"
                 "       mcr     p15, 0, %0, c7, c0, 4   @ Wait for interrupt\n"
                 "       mcr     p15, 0, %1, c1, c0, 0   @ Restore ICache enable\n"
                 "       msr     cpsr_c, %3	    @ Restore FIQ state"
                 : "=r"(reg_r0), "=r"(reg_r1), "=r"(reg_r2), "=r"(reg_r3), "=r"(reg_ip)::"memory", "cc");
}

#elif defined(ARM_ARCH_v6)

/**
 * @brief 打开 IRQ 与 FIQ 接收（ARMv6 实现）
 *
 * @details `cpsie if` 一条指令同时清 CPSR 的 I 位（IRQ 屏蔽）与
 *  *          F 位（FIQ 屏蔽），因此 ARMv6/ARMv7 分支下 FIQ 也会被打开，
 *  *          与 v5 分支只动 I 位不同。
 *  * @note 没有 `memory` clobber：编译器可以在其前后自由重排访存，
 *  *       对依赖中断开关顺序的路径不构成保证。属代码现状，本批仅登记不改。
 */
void arch_irq_enable(void)
{
    asm volatile("cpsie if");
}

/**
 * @brief 关闭 IRQ 与 FIQ 接收（ARMv6 实现）
 *
 * @details `cpsid if` 一条指令同时置 CPSR 的 I 位与 F 位，CPU 不再
 *  *          采样 IRQ 与 FIQ；已在执行的处理不会被抢占。
 *  * @note 与 v5 分支相比这里额外屏蔽了 FIQ；同样没有 `memory` clobber。
 *  *       属代码现状，本批仅登记不改。
 */
void arch_irq_disable(void)
{
    asm volatile("cpsid if");
}

/**
 * @brief 进入等待中断的低功耗状态（ARMv6 实现）
 *
 * @details 先把 0 写入 `c7, c10, 4` 排空写缓冲（DWB），避免 WFI 进入
 *  *          低功耗模式时写缓冲尚未落盘；再写 `c7, c0, 4` 执行 WFI。
 *  *          与 v5 分支不同，这里不关 I-Cache、也不临时屏蔽 FIQ。
 *  * @note `_tr0` 只是为第一条 `mcr` 提供 0 的载体，值被丢弃；
 *  *       `uint64_t` 与 32 位协处理器操作的宽度不一致，同 v5 分支。
 *  *       属代码现状，本批仅登记不改。
 *  * @note 唤醒条件取决于当时是否有 pending 中断；若调用时 IRQ 已被屏蔽
 *  *       且无 pending 中断，将永久等待。属代码现状，本批仅登记不改。
 */
void arch_irq_wfi(void)
{
    uint64_t _tr0;

    asm volatile("mov	%0, #0\n"
                 "mcr	p15, 0, %0, c7, c10, 4	@ DWB - WFI may enter a low-power mode\n"
                 "mcr	p15, 0, %0, c7, c0, 4	@ wait for interrupt\n"
                 : "=r"(_tr0)::"memory", "cc");
}

#else

/**
 * @brief 打开 IRQ 与 FIQ 接收（ARMv7 及以上实现）
 *
 * @details `cpsie if` 清 CPSR 的 I 位与 F 位，与 ARMv6 分支同一条指令。
 *  *          v7 及以上配置（`ARM_ARCH_v5`/`ARM_ARCH_v6` 均未定义）实际
 *  *          编译进去的是本分支，vexpress-a15、virt-v7、virt-v8 等
 *  *          平台都走这里。
 *  * @note 没有 `memory` clobber，问题同 ARMv6 分支。
 *  *       属代码现状，本批仅登记不改。
 */
void arch_irq_enable(void)
{
    asm volatile("cpsie if");
}

/**
 * @brief 关闭 IRQ 与 FIQ 接收（ARMv7 及以上实现）
 *
 * @details `cpsid if` 置 CPSR 的 I 位与 F 位，与 ARMv6 分支同一条指令；
 *  *          它与同分支的 `arch_irq_enable()` 成对出现。
 *  * @note 没有 `memory` clobber，问题同 ARMv6 分支。
 *  *       属代码现状，本批仅登记不改。
 */
void arch_irq_disable(void)
{
    asm volatile("cpsid if");
}

/**
 * @brief 执行 WFI 指令等待中断（ARMv7 及以上实现）
 *
 * @details ARMv7 起 `wfi` 是普通指令，无需再经
 *  *          `mcr p15, 0, r0, c7, c0, 4` 编码，也不必先排空写缓冲或关
 *  *          I-Cache，因此这里只剩一条指令。PE 进入低功耗等待态，
 *  *          直到出现中断事件或调试事件。
 *  * @note 未带 `memory` clobber；若 hypervisor 通过 `HCR.TWI` 捕获 WFI，
 *  *       本指令会转为异常（落到向量表的 Hyp Trap 或未定义指令槽），
 *  *       而不是等待中断。属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void arch_irq_wfi(void)
{
    asm volatile("wfi\n");
}

#endif
