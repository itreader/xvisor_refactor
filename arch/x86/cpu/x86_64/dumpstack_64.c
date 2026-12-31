/**
 *  Copyright (C) 1991, 1992  Linus Torvalds
 *  Copyright (C) 2000, 2001, 2002 Andi Kleen, SuSE Labs
 *
 * @file dumpstack_64.c
 * @brief x86_64 内核栈回溯与寄存器打印
 *
 * @details 源自 Linux 内核的同名代码，适配 Xvisor：识别异常（IST）
 *          栈、中断栈与执行栈的边界，沿栈回溯输出调用轨迹。
 */
#include <arch_regs.h>
#include <cpu_interrupts.h>
#include <libs/kallsyms.h>
#include <libs/stack_trace.h>
#include <stack_trace.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_stdio.h>

static char x86_stack_ids[][8] = {
    [REGULAR_INT_STACK] = "INT", [STACKFAULT_STACK] = "#SF", [DEBUG_STACK] = "#DB",     [NMI_STACK] = "NMI",
    [DOUBLEFAULT_STACK] = "#DF", [MCE_STACK] = "#MC",        [EXCEPTION_STACK] = "EXC",
};

extern uint8_t _ist_stacks_start, _ist_stacks_end, _stack_start, _stack_end;

/**
 * @brief 判断给定栈指针是否落在某个异常（IST）栈区间内
 *
 * 从 STACKFAULT_STACK 起遍历全部异常栈（跳过 0 号普通中断栈），
 * 逐个比较 stack 是否处于该栈的起止地址之间；命中后用 *usedp 位图
 * 去重，同一栈第二次出现时视为异常并停止查找。
 *
 * @param stack 待检查的栈指针数值
 * @param usedp 输入/输出参数，已遍历异常栈的位图，用于防止重复迭代
 * @param idp 输出参数，命中时写入该异常栈的标识字符串（如 "#DF"、"NMI"）
 * @return 命中时返回该异常栈的结束地址；未命中或重复命中时返回 NULL
 */
static uint64_t *in_exception_stack(uint64_t stack, unsigned *usedp, char **idp)
{
    unsigned k;
    uint64_t stacks_start = ((uint64_t)&_ist_stacks_start) + IRQ_STACK_SIZE;

    /*
     * Iterate over all exception stacks, and figure out whether
     * 'stack' is in one of them:
     * IST stack 0 is the regular interrupt stack.
     */
    for (k = STACKFAULT_STACK; k < N_EXCEPTION_STACKS; k++) {
        uint64_t end = stacks_start - IRQ_STACK_SIZE;
        stacks_start -= IRQ_STACK_SIZE;

        /*
         * Is 'stack' above this exception frame's end?
         * If yes then skip to the next frame.
         */
        if (stack <= end) {
            continue;
        }

        /*
         * Is 'stack' above this exception frame's start address?
         * If yes then we found the right frame.
         */
        if (stack <= end - IRQ_STACK_SIZE) {
            /*
             * Make sure we only iterate through an exception
             * stack once. If it comes up for the second time
             * then there's something wrong going on - just
             * break out and return NULL:
             */
            if (*usedp & (1U << k)) {
                break;
            }

            *usedp |= 1U << k;
            *idp = x86_stack_ids[k];
            return (uint64_t *)end;
        }
    }

    return NULL;
}

/**
 * @brief 判断栈指针是否处于指定栈的上界与下界之间
 *
 * 栈向低地址增长，区间判定为 (irq_stack_end, irq_stack]。
 *
 * @param stack 待检查的栈指针
 * @param irq_stack 栈的较高地址端（栈顶方向）
 * @param irq_stack_end 栈的较低地址端（栈底方向）
 * @return 位于区间内返回 1，否则返回 0
 */
static inline int in_irq_stack(uint64_t *stack, uint64_t *irq_stack, uint64_t *irq_stack_end)
{
    return (stack <= irq_stack && stack > irq_stack_end);
}

/*
 * x86-64 can have up to three kernel stacks:
 * process stack
 * interrupt stack
 * severe exception (double fault, nmi, stack fault, debug, mce) hardware stack
 */
/**
 * @brief 跨多个内核栈执行一次完整的栈回溯
 *
 * x86_64 上最多存在三类栈：进程（执行）栈、中断栈与严重异常硬件栈。
 * 本函数从给定栈指针出发循环判定当前所处栈类型：异常栈则借助
 * in_exception_stack() 定位并通过倒数第二个指针链接下一栈继续回溯；
 * 中断栈或执行栈则调用 ops->walk_stack() 逐级回溯栈帧；均不匹配时
 * 按线程栈处理并结束循环。ops 回调返回负值时提前终止。
 *
 * @param regs 寄存器上下文，用于取初始 rsp/rip；可为 NULL
 * @param stack 初始栈指针；为 NULL 时取 regs->rsp，regs 也为 NULL 时
 *              借用局部 dummy 变量地址
 * @param bp 初始帧基址（frame pointer）；为 0 时由 stack_frame(regs)
 *           或 get_bp() 宏获取
 * @param ops 栈回溯操作回调集合（stack/walk_stack/address 等）
 * @param data 传递给 ops 各回调的私有数据
 */
void dump_trace(struct arch_regs *regs, uint64_t *stack, uint64_t bp, const struct stack_trace_ops *ops, void *data)
{
    uint64_t  irq_stack_start       = (uint64_t)(&_ist_stacks_start - ((REGULAR_INT_STACK - 1) * IRQ_STACK_SIZE));
    uint64_t *irq_stack_end         = (uint64_t *)(irq_stack_start - IRQ_STACK_SIZE);
    uint64_t *execution_stack_end   = (uint64_t *)&_stack_end;
    uint64_t *execution_stack_start = (uint64_t *)&_stack_start;
    unsigned  used                  = 0;
    uint64_t  dummy;
    uint64_t *irq_stack;
    uint64_t *execution_stack;
    execution_stack = (uint64_t *)((uint64_t)execution_stack_end + (EXEC_STACK_SIZE - 64) / sizeof(*execution_stack));
    irq_stack       = (uint64_t *)(irq_stack_end + (IRQ_STACK_SIZE - 64) / sizeof(*irq_stack));

    if (!stack) {
        if (regs) {
            stack = (uint64_t *)regs->rsp;
        } else {
            stack = &dummy;
        }
    }

    if (!bp) {
        bp = stack_frame(regs);

        if (!bp) {
            get_bp(bp);
        }
    }

    /*
     * Print function call entries in all stacks, starting at the
     * current stack address. If the stacks consist of nested
     * exceptions
     */
    for (;;) {
        char     *id;
        uint64_t *estack_end;

        if ((estack_end = in_exception_stack((uint64_t)stack, &used, &id)) != 0) {
            if (ops->stack(data, id) < 0) {
                break;
            }

            bp = ops->walk_stack(stack, bp, ops, data, estack_end);
            ops->stack(data, "<EOE>");
            /*
             * We link to the next stack via the
             * second-to-last pointer (index -2 to end) in the
             * exception stack:
             */
            stack = (uint64_t *)estack_end[-2];
            continue;
        } else if (irq_stack_end && in_irq_stack(stack, irq_stack, irq_stack_end)) {
            if (regs) {
                ops->address(data, regs->rip, 1);
            }

            if (ops->stack(data, "IRQ") < 0) {
                break;
            }

            irq_stack_end = (uint64_t *)(regs->rsp & ~(IRQ_STACK_SIZE - 1));
            bp            = ops->walk_stack(stack, bp, ops, data, irq_stack_end);
            break;
        } else if (execution_stack_end && in_irq_stack(stack, execution_stack_start, execution_stack_end)) {
            if (regs) {
                ops->address(data, regs->rip, 1);
            }

            if (ops->stack(data, "EXEC") < 0) {
                break;
            }

            bp                  = ops->walk_stack(stack, bp, ops, data, execution_stack_end);
            /*
             * We link to the next stack (which would be
             * the process stack normally) the last
             * pointer (index -1 to end) in the IRQ stack:
             */
            stack               = (uint64_t *)(execution_stack_end[-1]);
            execution_stack_end = NULL;
            ops->stack(data, "EOI");
            continue;
        } else {
            if (regs) {
                ops->address(data, regs->rip, 1);
            }

            if (ops->stack(data, "EXEC") < 0) {
                break;
            }

            execution_stack_end = (uint64_t *)(regs->rsp & ~(CONFIG_THREAD_STACK_SIZE - 1));

            bp                  = ops->walk_stack(stack, bp, ops, data, execution_stack_end);
        }

        break;
    }
}

/**
 * @brief 以十六进制逐行打印栈内容并接续调用栈轨迹输出
 *
 * 从 sp 起最多打印 kstack_depth_to_print 个栈槽（每
 * STACKSLOTS_PER_LINE 个换行），期间检测是否进入 IST 中断栈区，
 * 到达栈尾时打印 <EOI> 并跟随链接指针；随后调用
 * show_trace_log_lvl() 输出符号化回溯。
 *
 * @param regs 寄存器上下文，透传给 show_trace_log_lvl()
 * @param sp 起始栈指针；为 NULL 时取自身局部变量地址（调试用，
 *            即打印当前 CPU 的回溯）
 * @param bp 帧基址，透传给 show_trace_log_lvl()
 * @param log_lvl 日志级别标记，透传给 show_trace_log_lvl()
 */
void show_stack_log_lvl(struct arch_regs *regs, uint64_t *sp, uint64_t bp, char *log_lvl)
{
    uint64_t *irq_stack_end;
    uint64_t *irq_stack;
    uint64_t *stack;
    int       i;

    irq_stack     = (uint64_t *)&_ist_stacks_start;
    irq_stack_end = (uint64_t *)((uint64_t)irq_stack + 0x1000UL);

    /*
     * Debugging aid: "show_stack(NULL, NULL);" prints the
     * back trace for this cpu:
     */
    if (sp == NULL) {
        sp = (uint64_t *)&sp;
    }

    extern int kstack_depth_to_print;
    stack = sp;

    for (i = 0; i < kstack_depth_to_print; i++) {
        if (stack >= irq_stack && stack <= irq_stack_end) {
            if (stack == irq_stack_end) {
                stack = (uint64_t *)(irq_stack_end[-1]);
                vmm_printf(" <EOI> ");
            }
        } else {
            if (i && ((i % STACKSLOTS_PER_LINE) == 0)) {
                vmm_printf("\n");
            }

            vmm_printf(" %016lx", *stack++);
            // touch_nmi_watchdog();
        }
    }

    vmm_printf("\n");
    show_trace_log_lvl(regs, sp, bp, log_lvl);
}

/**
 * @brief 打印寄存器上下文及段寄存器等未保存进上下文的状态
 *
 * 先输出 RIP/RSP/EFLAGS 与全部通用寄存器，再用内联汇编实时读取
 * DS/CS/ES 及 FS/GS 段选择子。读取 FS/GS 基址、CR0-CR4 等额外状态
 * 的分支当前以 #if 0 关闭，因此 all 参数暂未生效（保留接口）。
 *
 * @param regs 待打印的寄存器上下文
 * @param all 预留参数：非 0 时原设计继续打印控制寄存器与段基址，
 *            对应代码目前被禁用
 */
void __show_regs(struct arch_regs *regs, int all)
{
    // uint64_t cr0 = 0L, cr2 = 0L, cr3 = 0L, cr4 = 0L, fs, gs, shadowgs;
    // uint64_t d0, d1, d2, d3, d6, d7;
    uint32_t fsindex, gsindex;
    uint32_t ds, cs, es;

    vmm_printf("RIP: %04lx:[<%016lx>] ", regs->cs & 0xffff, regs->rip);
    vmm_printf("RSP: %04lx:%016lx  EFLAGS: %08lx\n", regs->ss, regs->rsp, regs->rflags);
    vmm_printf("RAX: %016lx RBX: %016lx RCX: %016lx\n", regs->rax, regs->rbx, regs->rcx);
    vmm_printf("RDX: %016lx RSI: %016lx RDI: %016lx\n", regs->rdx, regs->rsi, regs->rdi);
    vmm_printf("RBP: %016lx R08: %016lx R09: %016lx\n", regs->rbp, regs->r8, regs->r9);
    vmm_printf("R10: %016lx R11: %016lx R12: %016lx\n", regs->r10, regs->r11, regs->r12);
    vmm_printf("R13: %016lx R14: %016lx R15: %016lx\n", regs->r13, regs->r14, regs->r15);

    asm("movl %%ds,%0" : "=r"(ds));
    asm("movl %%cs,%0" : "=r"(cs));
    asm("movl %%es,%0" : "=r"(es));
    asm("movl %%fs,%0" : "=r"(fsindex));
    asm("movl %%gs,%0" : "=r"(gsindex));

#if 0
    fs = rdmsrl(MSR_FS_BASE);
    gs = rdmsrl(MSR_GS_BASE);
    shadowgs = rdmsrl(MSR_KERNEL_GS_BASE);

    if (!all)
        return;

    cr0 = read_cr0();
    cr2 = read_cr2();
    cr3 = read_cr3();
    cr4 = read_cr4();

    vmm_printf("FS:  %016lx(%04x) GS:%016lx(%04x) knlGS:%016lx\n",
               fs, fsindex, gs, gsindex, shadowgs);
    vmm_printf("CS:  %04x DS: %04x ES: %04x CR0: %016lx\n", cs, ds,
               es, cr0);
    vmm_printf("CR2: %016lx CR3: %016lx CR4: %016lx\n", cr2, cr3,
               cr4);
#endif
}

/**
 * @brief 打印完整的寄存器现场：寄存器组 + 栈内容 + 符号回溯
 *
 * 先调用 __show_regs() 输出寄存器，再以 regs->rsp 为起点调用
 * show_stack_log_lvl() 打印栈内容并触发轨迹回溯。
 *
 * @param regs 待打印的寄存器上下文
 */
void show_regs(struct arch_regs *regs)
{
    // int i;
    uint64_t sp;
    // uint32_t code_prologue = code_bytes * 43 / 64;
    // uint32_t code_len = code_bytes;
    // unsigned char c;
    // uint8_t *ip;

    sp = regs->rsp;
    __show_regs(regs, 1);

    vmm_printf("Stack:\n");
    show_stack_log_lvl(regs, (uint64_t *)sp, 0, 0);

#if 0
    vmm_printf("Code: ");
    ip = (uint8_t *)regs->rip - code_prologue;

    if (ip < (uint8_t *)VMM_PAGE_OFFSET) {
        /* try starting at IP */
        ip = (uint8_t *)regs->rip;
        code_len = code_len - code_prologue + 1;
    }

#endif
}
