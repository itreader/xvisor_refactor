/**
 * Copyright (c) 2010 Himanshu Chauhan.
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
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief source code for handling cpu interrupts
 */

#include <arch_cpu.h>
#include <arch_guest_helper.h>
#include <arch_sections.h>
#include <cpu_exception_tables.h>
#include <cpu_interrupts.h>
#include <libs/stringlib.h>
#include <stack_trace.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_irq.h>
#include <vmm_scheduler.h>
#include <vmm_stdio.h>
#include <vmm_types.h>

#undef __DEBUG
// #define __DEBUG

#ifdef __DEBUG
#define debug_print(fmt, args...) vmm_printf("cpu_interrupt[%d]: " fmt, __LINE__, ##args)
#else
#define debug_print(fmt, args...)                                                                                                                    \
    {                                                                                                                                                \
    }
#endif

static struct gate_descriptor int_desc_table[256] __attribute__((aligned(8)));
static struct idt64_ptr       iptr;
static struct tss_64          vmm_tss __attribute__((aligned(8)));
extern struct tss64_desc      __xvisor_tss_64_desc;

#define VIRT_TO_PHYS(ptr)                                                                                                                            \
    ({                                                                                                                                               \
        physical_addr_t pa = 0x0;                                                                                                                    \
        vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)ptr, &pa);                                                                              \
        pa;                                                                                                                                          \
    })

/**
 * @brief 重新加载宿主 TSS 描述符
 *
 * @details 把全局 64 位 TSS 描述符的类型字段置为 available（可用的 64 位 TSS），
 *          再以 VMM_TSS_SEG_SEL 执行 ltr 让 TR 指向该描述符。
 */
void reload_host_tss(void)
{
    struct tss64_desc *tss_64_desc = &__xvisor_tss_64_desc;

    tss_64_desc->tbt.bits.type     = _GATE_TYPE_TSS_AVAILABLE;

    __asm__ volatile("ltr %w0\n\t" ::"q"(VMM_TSS_SEG_SEL));
}

/**
 * @brief 安装中断描述符表（IDT）
 *
 * 清零 256 项中断描述符表，将 IDTR 基址设为其物理地址、
 * 界限设为表长减一，并执行 lidt 加载。
 *
 * @return 始终返回 0
 */
static int install_idt(void)
{
    memset(&int_desc_table, 0, sizeof(int_desc_table));

    iptr.idt_base  = VIRT_TO_PHYS(&int_desc_table[0]);
    iptr.idt_limit = sizeof(int_desc_table) - 1;

    __asm__ volatile("lidt (%0)\n\t" ::"r"(&iptr));

    return 0;
}

/**
 * @brief 设置指定编号的 IDT 中断描述符表项（仅陷阱门、中断门与调用门，无任务门）
 *
 * 按 flags 指定门类型填表：拆分 handler_base 物理地址写入表项的偏移字段，
 * 段选择子固定为 VMM_CODE_SEG_SEL，特权级固定为 ring 0，最后置存在位。
 *
 * @param[in] gatenum      IDT 表项编号（须小于 NR_GATES）
 * @param[in] handler_base 处理程序入口的物理基址
 * @param[in] flags        门类型标志（IDT_GATE_TYPE_INTERRUPT/TRAP/CALL 之一）
 * @param[in] ist          中断栈（IST）编号
 * @return 成功返回 VMM_OK；表项编号越界或门类型非法返回 VMM_ERR_FAIL
 */
static int set_idt_gate_handler(uint32_t gatenum, physical_addr_t handler_base, uint32_t flags, uint8_t ist)
{
    if (gatenum >= NR_GATES) {
        return VMM_ERR_FAIL;
    }

    struct gate_descriptor *idt_entry = &int_desc_table[gatenum];

    idt_entry->ot.bits.z              = 0;

    idt_entry->ot.bits.dpl            = 0; /* RING 0 */

    idt_entry->ot.bits.ist            = ist;

    idt_entry->ot.bits.offset         = ((handler_base >> 16) & 0xFFFFUL);

    idt_entry->ot.bits.rz             = 0;

    if (flags & IDT_GATE_TYPE_INTERRUPT) {
        idt_entry->ot.bits.type = _GATE_TYPE_INTERRUPT;
    } else if (flags & IDT_GATE_TYPE_TRAP) {
        idt_entry->ot.bits.type = _GATE_TYPE_TRAP;
    } else if (flags & IDT_GATE_TYPE_CALL) {
        idt_entry->ot.bits.type = _GATE_TYPE_CALL;
    } else {
        memset(idt_entry, 0, sizeof(*idt_entry));
        return VMM_ERR_FAIL;
    }

    idt_entry->sso.bits.offset   = handler_base & 0xFFFFUL;
    idt_entry->sso.bits.selector = VMM_CODE_SEG_SEL;

    idt_entry->off.bits.offset   = ((handler_base >> 32) & 0xFFFFFFFFUL);

    idt_entry->ot.bits.present   = 1;

    return VMM_OK;
}

/**
 * @brief 以中断门形式填充指定 IDT 表项
 *
 * @param[in] intrno 中断号（IDT 表项编号）
 * @param[in] addr   处理程序入口的物理地址
 * @param[in] ist    中断栈（IST）编号
 */
static inline void set_interrupt_gate(uint8_t intrno, physical_addr_t addr, uint8_t ist)
{
    set_idt_gate_handler(intrno, addr, IDT_GATE_TYPE_INTERRUPT, ist);
}

/**
 * @brief 以陷阱门形式填充指定 IDT 表项
 *
 * @param[in] trapno 陷阱（异常）号（IDT 表项编号）
 * @param[in] addr   处理程序入口的物理地址
 * @param[in] ist    中断栈（IST）编号
 */
static inline void set_trap_gate(uint8_t trapno, physical_addr_t addr, uint8_t ist)
{
    set_idt_gate_handler(trapno, addr, IDT_GATE_TYPE_TRAP, ist);
}

/**
 * @brief 填充 64 位任务状态段（TSS）的 IST 栈指针
 *
 * 从 _ist_stacks_start 起为每个 IST 栈分配一页（PAGE_SIZE），
 * 依次将各栈顶地址按低 32 位、高 32 位写入 init_tss 的 ist 字段。
 *
 * @param[out] init_tss 待初始化 IST 栈指针的 64 位 TSS 结构
 */
static void setup_tss64(struct tss_64 *init_tss)
{
    extern uint8_t _ist_stacks_start;
    int            i;
    uint32_t      *tss_stacks  = (uint32_t *)(&init_tss->ist1_lo);
    uint64_t       stack_start = (uint64_t)&_ist_stacks_start;

    for (i = 0; i < (2 * NR_IST_STACKS); i += 2) {
        debug_print("stack[%d]: %lx%lx\n", i, stack_start >> 32, stack_start & 0xFFFFFFFFUL);
        tss_stacks[i]     = (uint32_t)(stack_start & 0xFFFFFFFFUL);
        tss_stacks[i + 1] = (uint32_t)((stack_start >> 32) & 0xFFFFFFFFUL);
        stack_start -= PAGE_SIZE;
    }
}

/**
 * @brief 安装 64 位 TSS 描述符并加载任务状态段
 *
 * 将 init_tss 的物理基址与界限按 64 位 TSS 描述符格式填入
 * __xvisor_tss_64_desc，随后执行 ltr 加载 TSS 选择子。
 *
 * @param[in] init_tss 已填好的 64 位 TSS 结构
 */
static void install_tss_64_descriptor(struct tss_64 *init_tss)
{
    physical_addr_t    tss_base       = VIRT_TO_PHYS(init_tss);
    uint32_t           tss_seg_sel    = VMM_TSS_SEG_SEL;
    struct tss64_desc *tss_64_desc    = &__xvisor_tss_64_desc;

    tss_64_desc->tbl.bits.tss_base1   = (tss_base & 0xFFFFUL);
    tss_64_desc->tbl.bits.tss_limit   = sizeof(*init_tss) - 1;

    tss_64_desc->tbt.bits.tss_base2   = ((tss_base >> 16) & 0xFFUL);
    tss_64_desc->tbt.bits.type        = _GATE_TYPE_TSS_AVAILABLE;
    tss_64_desc->tbt.bits.dpl         = 0; /* ring 0 */
    tss_64_desc->tbt.bits.present     = 1;
    tss_64_desc->tbt.bits.limit       = 0;
    tss_64_desc->tbt.bits.tss_base3   = ((tss_base >> 24) & 0xFFUL);
    tss_64_desc->tbt.bits.granularity = 0; /* count in bytes */
    tss_64_desc->tbt.bits.avl         = 0;

    tss_64_desc->tb.bits.tss_base4    = ((tss_base >> 32) & 0xFFFFFFFFUL);

    __asm__ volatile("ltr (%0)\n\t" ::"r"(&tss_seg_sel));
}

/**
 * @brief 安装 IDT 的中断门与异常陷阱门
 *
 * @details 第一轮为全部向量安装默认门：大于等于 USER_DEFINED_IRQ_BASE 的向量
 *          使用 __IRQ_32 桩并按 128 字节步进递增地址、使用普通中断栈；其余
 *          向量使用 _generic_handler 和异常栈。第二轮为除法错误、调试、断点、
 *          溢出、越界、非法指令、设备不可用、双重错误、无效 TSS、段不存在、
 *          栈错误、GPF、x87/SIMD 错误等异常安装专用陷阱门（双重错误用独立栈），
 *          并为 NMI 与缺页安装中断门（分别使用 NMI 栈与调试栈）。
 */
static void setup_gate_handlers(void)
{
    uint32_t i;
    uint64_t user_irq_base = VIRT_TO_PHYS(__IRQ_32);

    /* Install default handler for all interrupts, then cherry pick */
    for (i = 0; i < NR_IRQ_VECTORS; i++) {
        if (i >= USER_DEFINED_IRQ_BASE) {
            set_interrupt_gate(i, user_irq_base, REGULAR_INT_STACK);
            user_irq_base += IRQ_VECTOR_ALIGN_SZ; /* 128 instructions */
        } else {
            set_interrupt_gate(i, VIRT_TO_PHYS(_generic_handler), EXCEPTION_STACK);
        }
    }

    set_trap_gate(0, VIRT_TO_PHYS(_exception_div_error), EXCEPTION_STACK);      /* divide error */
    set_trap_gate(1, VIRT_TO_PHYS(_exception_debug), DEBUG_STACK);              /* debug */
    set_trap_gate(3, VIRT_TO_PHYS(_exception_bp), EXCEPTION_STACK);             /* Breakpoint */
    set_trap_gate(4, VIRT_TO_PHYS(_exception_ovf), EXCEPTION_STACK);            /* Overflow */
    set_trap_gate(5, VIRT_TO_PHYS(_exception_bounds), EXCEPTION_STACK);         /* Bounds error */
    set_trap_gate(6, VIRT_TO_PHYS(_exception_inval_opc), EXCEPTION_STACK);      /* Invalid Opcode */
    set_trap_gate(7, VIRT_TO_PHYS(_exception_no_dev), EXCEPTION_STACK);         /* Dev not avail */
    set_trap_gate(8, VIRT_TO_PHYS(_exception_double_fault), DOUBLEFAULT_STACK); /* double fault */
    set_trap_gate(9, VIRT_TO_PHYS(_exception_coproc_overrun), EXCEPTION_STACK); /* coproc seg ovrn */
    set_trap_gate(10, VIRT_TO_PHYS(_exception_inval_tss), EXCEPTION_STACK);     /* invalid tss */
    set_trap_gate(11, VIRT_TO_PHYS(_exception_missing_seg), EXCEPTION_STACK);   /* seg not present */
    set_trap_gate(12, VIRT_TO_PHYS(_exception_missing_stack), EXCEPTION_STACK); /* stack segment */
    set_trap_gate(13, VIRT_TO_PHYS(_exception_gpf), EXCEPTION_STACK);           /* GPF */
    set_trap_gate(16, VIRT_TO_PHYS(_exception_coproc_err), EXCEPTION_STACK);    /* coproc error */
    set_trap_gate(17, VIRT_TO_PHYS(_exception_align_check), MCE_STACK);         /* alignment check */
    set_trap_gate(18, VIRT_TO_PHYS(_exception_machine_check), MCE_STACK);       /* machine check */
    set_trap_gate(19, VIRT_TO_PHYS(_exception_simd_err), EXCEPTION_STACK);      /* simd coproc error */

    set_interrupt_gate(2, VIRT_TO_PHYS(_exception_nmi), NMI_STACK);             /* NMI */
    set_interrupt_gate(14, VIRT_TO_PHYS(_exception_page_fault), DEBUG_STACK);   /* page fault */
}

/**
 * @brief 初始化 CPU 中断/异常子系统
 *
 * 依次填充并安装 64 位 TSS，加载 IDT，再设置各门处理程序表项。
 *
 * @return 始终返回 0
 */
int __cpuinit arch_cpu_irq_setup(void)
{
    setup_tss64(&vmm_tss);
    install_tss_64_descriptor(&vmm_tss);
    install_idt();
    setup_gate_handlers();

    return 0;
}

/**
 * @brief 转储虚拟 CPU 现场寄存器组（实现在 cpu_vcpu_helper.c）
 *
 * @param[in] regs 待转储的寄存器组
 */
extern void dump_vcpu_regs(arch_regs_t *regs);

/**
 * @brief 打印栈回溯信息（实现在 libs/common/stack_trace.c）
 *
 * @param[in] trace 待打印的栈回溯结构
 */
extern void print_stack_trace(struct stack_trace *trace);

#define do_panic_dump(regs, msg, args...)                                                                                                            \
    do {                                                                                                                                             \
        struct stack_trace trace;                                                                                                                    \
        uint64_t           entries[16];                                                                                                              \
                                                                                                                                                     \
        vmm_printf(msg, ##args);                                                                                                                     \
        trace.nr_entries  = 0;                                                                                                                       \
        trace.max_entries = 16;                                                                                                                      \
        trace.entries     = entries;                                                                                                                 \
        trace.skip        = 0;                                                                                                                       \
                                                                                                                                                     \
        dump_vcpu_regs(regs);                                                                                                                        \
        vmm_printf("\n");                                                                                                                            \
        arch_save_stack_trace_regs(regs, &trace);                                                                                                    \
        vmm_printf("call trace:\n");                                                                                                                 \
        print_stack_trace(&trace);                                                                                                                   \
    } while (0);

/* All Handlers */
/**
 * @brief 页错误异常（#PF，异常 14）处理程序
 *
 * 从 CR2 取出出错线性地址；若 fixup_exception() 无法修复该异常，
 * 则转储寄存器与调用栈后陷入死循环。
 *
 * @param[in] error CPU 压栈的页错误错误码（当前实现未使用）
 * @param[in] regs  异常现场的寄存器组
 * @return 修复成功返回 VMM_OK；未修复时不返回（死循环）
 */
int do_page_fault(int error, arch_regs_t *regs)
{
    uint64_t    bad_vaddr;
    vmm_vcpu_t *cvcpu = NULL;

    __asm__ __volatile__("movq %%cr2, %0\n\t" : "=r"(bad_vaddr));

    if (!fixup_exception(regs)) {
        vmm_printf("\n\n");
        cvcpu = vmm_scheduler_current_vcpu();

        if (cvcpu) {
            do_panic_dump(regs, "Unhandled access from VMM vcpu %s @ address %lx\n", cvcpu->name, bad_vaddr);
        } else {
            do_panic_dump(regs, "(Page Fault): Unhandled VMM access to address %lx\n", bad_vaddr);
        }

        while (1)
            ; /* Should never reach here. */
    }

    return VMM_OK;
}

/**
 * @brief 断点异常（#BP，异常 3）处理程序
 *
 * 转储寄存器与调用栈后进入死循环。
 *
 * @param[in] intno 中断/异常号（当前实现未使用）
 * @param[in] regs  异常现场的寄存器组
 * @return 不返回（始终死循环）
 */
int do_breakpoint(int intno, arch_regs_t *regs)
{
    do_panic_dump(regs, "Unhandled breakpoint in VMM code.\n");

    for (;;) {
    }
}

/**
 * @brief 通用异常处理程序
 *
 * 尝试用 fixup_exception() 修复；无法修复时打印异常号并转储现场后死循环。
 *
 * @param[in] intno 异常号
 * @param[in] regs  异常现场的寄存器组
 * @return 修复成功返回 VMM_OK；未修复时不返回（死循环）
 */
int do_generic_exception_handler(int intno, arch_regs_t *regs)
{
    if (!fixup_exception(regs)) {
        vmm_printf("Unhandled exception %d\n", intno);
        do_panic_dump(regs, "Unhandled exception in VMM code.\n");

        for (;;) {
        }
    }

    return VMM_OK;
}

/**
 * @brief 一般保护性异常（#GP，异常 13）处理程序
 *
 * 无法用 fixup_exception() 修复时转储现场并死循环。
 *
 * @param[in] intno 异常号（当前实现未使用）
 * @param[in] regs  异常现场的寄存器组
 * @return 修复成功返回 VMM_OK；未修复时不返回（死循环）
 */
int do_gpf(int intno, arch_regs_t *regs)
{
    if (!fixup_exception(regs)) {
        do_panic_dump(regs, "(General Proctection Fault)\n");

        for (;;) {
            /* Should never reach here. */
        }
    }

    return VMM_OK;
}

/**
 * @brief 通用中断处理程序（软件中断向量 0x80 与用户定义 IRQ 向量）
 *
 * 向量 0x80 按 rdi 区分：Guest 停机、vCPU 退出或孤儿 vCPU 抢占；
 * 其余向量减去 USER_DEFINED_IRQ_BASE 换算为 IRQ 号，在调度器
 * 中断进出保护下执行通用 IRQ。
 *
 * @param[in] intno 中断向量号
 * @param[in] regs  中断现场的寄存器组
 * @return 始终返回 0
 */
int do_generic_int_handler(int intno, arch_regs_t *regs)
{
    struct vmm_guest       *guest;
    struct vcpu_hw_context *context = NULL;

    if (intno == 0x80) {
        if (regs->rdi == GUEST_HALT_SW_CODE) {
            guest = (struct vmm_guest *)regs->rsi;
            vmm_manager_guest_halt(guest);
        } /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









else if (regs->rdi == GUEST_VM_EXIT_SW_CODE) {
            context = (struct vcpu_hw_context *)regs->rsi;

            vmm_scheduler_irq_enter(regs, TRUE);
            context->vcpu_exit(context);
            vmm_scheduler_irq_exit(regs);
        } else {
            vmm_scheduler_preempt_orphan(regs);
        }
    } else {
        /* Get interrupt number from Vector number */
        intno -= USER_DEFINED_IRQ_BASE;

        vmm_scheduler_irq_enter(regs, FALSE);
        vmm_host_generic_irq_exec(intno);
        vmm_scheduler_irq_exit(regs);
    }

    return 0;
}
