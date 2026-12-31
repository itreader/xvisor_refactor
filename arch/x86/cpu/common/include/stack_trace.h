/**
 * @file arch/x86/cpu/common/include/stack_trace.h
 * @brief 中文简要说明
 */
/*
 *  Copyright (C) 1991, 1992  Linus Torvalds
 *  Copyright (C) 2000, 2001, 2002 Andi Kleen, SuSE Labs
 */

/**
 * @file stack_trace.h
 * @brief x86 调用栈回溯的接口、回调结构与栈尺寸常量声明
 *
 * @details 声明沿帧指针链回溯栈帧的 walk_stack_t 回调集合
 *          struct stack_trace_ops、栈顶帧布局 struct stack_frame，
 *          以及 print_context_stack()、dump_trace()、
 *          show_stack_log_lvl() 等回溯与转储接口。接口形式改编自
 *          Linux 内核的 arch/x86 栈回溯实现。
 */

#ifndef _ASM_X86_STACKTRACE_H
#define _ASM_X86_STACKTRACE_H

#include <arch_regs.h>
#include <libs/kallsyms.h>
#include <libs/stack_trace.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_stdio.h>

/** @brief 栈回溯时最多打印的帧深度，值为负表示不限制深度 */
extern int vmm_stack_depth_to_print;

/** @name 栈尺寸与转储格式常量
 * @{
 */
#define STACKSLOTS_PER_LINE 4       /**< 十六进制转储栈内容时每行显示的槽位数 */
#define IRQ_STACK_SIZE      0x1000UL /**< 中断栈大小（4KB），dump_trace() 用于判定栈边界 */
#define EXEC_STACK_SIZE     0x2000UL /**< 异常栈大小（8KB），dump_trace() 用于判定栈边界 */
/** @} */

/** @brief 栈回溯回调集合的前置声明，定义见本文件后部 */
struct stack_trace_ops;

/**
 * @brief 栈回溯遍历函数类型
 *
 * 从 stack 指向的栈、bp 给出的帧指针开始沿栈帧链回溯，每遇到一个返回
 * 地址就通过 ops->address 上报，直到达到栈底 end。
 *
 * @param stack 起始栈指针
 * @param bp 起始帧指针
 * @param ops 回溯回调集合
 * @param data 透传给回调的私有数据
 * @param end 栈底地址，用于限定回溯范围
 * @return 回溯终止时所在的栈帧地址
 */
typedef uint64_t (*walk_stack_t)(uint64_t *stack, uint64_t bp, const struct stack_trace_ops *ops, void *data, uint64_t *end);

/**
 * @brief 逐字扫描栈并上报落在 Xvisor 代码段内的可疑返回地址
 *
 * @param stack 起始栈指针
 * @param bp 当前帧的帧指针
 * @param ops 栈回溯回调集合
 * @param data 传递给回调的私有数据
 * @param end 栈底地址，限定扫描范围
 * @return 返回回溯推进后的帧指针
 *
 * @details 定义目前位于 dumpstack.c 的禁用代码块中，仅作接口保留。
 */
extern uint64_t print_context_stack(uint64_t *stack, uint64_t bp, const struct stack_trace_ops *ops, void *data, uint64_t *end);

/**
 * @brief 沿帧指针链回溯调用栈并逐个上报可信返回地址
 *
 * @param stack 起始栈指针（实现中未直接使用，回溯从 bp 指向的帧开始）
 * @param bp 当前帧的帧指针
 * @param ops 栈回溯回调集合，经 ops->address 上报每个返回地址
 * @param data 传递给回调的私有数据
 * @param end 栈底地址，用于限定回溯范围
 * @return 返回回溯终止时所在的栈帧地址
 */
extern uint64_t print_context_stack_bp(uint64_t *stack, uint64_t bp, const struct stack_trace_ops *ops, void *data, uint64_t *end);

/* Generic stack tracer with callbacks */

/**
 * @brief 栈回溯回调集合
 *
 * @details 由 dump_trace() 及各 walk_stack 实现共同使用：回溯过程中每
 *          得到一个返回地址就调用 address()，每识别出一个栈段（执行栈、
 *          中断栈、异常栈）就调用 stack()，栈段函数返回负值表示停止转储。
 */
struct stack_trace_ops {
    void (*address)(void *data, uint64_t address, int reliable); /**< 上报一个返回地址，reliable 非 0 表示来自帧指针链 */
    /* On negative return stop dumping */
    int (*stack)(void *data, char *name); /**< 上报一个栈段标识，返回负值表示停止转储 */
    walk_stack_t walk_stack; /**< 栈帧遍历实现，dump_trace() 按栈段直接调用 */
};

/**
 * @brief 保存指定寄存器上下文的调用栈回溯到 stack_trace 缓冲区
 *
 * @param regs 待回溯的寄存器上下文
 * @param trace 输出栈回溯结构，收集结束后追加 0 作为终止标记
 */
void arch_save_stack_trace_regs(struct arch_regs *regs, struct stack_trace *trace);

/**
 * @brief 以回调方式遍历执行栈、中断栈与异常栈的调用栈
 *
 * @param regs 寄存器上下文，可为 NULL；非空时先上报其 rip
 * @param stack 起始栈指针，为 NULL 时由 regs->rsp 或本地变量地址推导
 * @param bp 起始帧指针，为 0 时依次由 regs->rbp、当前 rbp 推导
 * @param ops 栈回溯回调集合（stack、address、walk_stack）
 * @param data 传递给各回调的私有数据
 */
void dump_trace(struct arch_regs *regs, uint64_t *stack, uint64_t bp, const struct stack_trace_ops *ops, void *data);

/** @name 栈转储辅助宏
 * @{
 */
#define STACKSLOTS_PER_LINE 4       /**< 与文件前部同名宏重复定义，取值一致（每行 4 个栈槽） */
#define get_bp(bp)          asm("movq %%rbp, %0" : "=r"(bp) :) /**< 用内联汇编把当前 rbp 取值写入变量 bp */
/** @} */

/**
 * @brief 获取指定上下文对应的帧指针
 *
 * @param regs 寄存器上下文，可为 NULL
 * @return regs 非空时返回其 rbp，否则返回 0
 */
static inline uint64_t stack_frame(struct arch_regs *regs)
{
    if (regs) {
        return regs->rbp;
    }

    return 0;
}

/**
 * @brief 打印带日志级别前缀的调用栈回溯
 *
 * @param regs 触发回溯时的寄存器上下文，可为 NULL
 * @param stack 起始栈指针，可为 NULL
 * @param bp 起始帧指针，为 0 时自动获取
 * @param log_lvl 打印每行时使用的前缀字符串
 */
extern void show_trace_log_lvl(struct arch_regs *regs, uint64_t *stack, uint64_t bp, char *log_lvl);

/**
 * @brief 以十六进制转储栈内容并接着打印调用栈回溯
 *
 * @param regs 寄存器上下文，透传给 show_trace_log_lvl，可为 NULL
 * @param sp 起始栈指针，为 NULL 时取本地变量地址以打印当前 CPU 的调用栈
 * @param bp 起始帧指针，透传给 show_trace_log_lvl
 * @param log_lvl 日志级别前缀，透传给 show_trace_log_lvl
 */
extern void show_stack_log_lvl(struct arch_regs *regs, uint64_t *sp, uint64_t bp, char *log_lvl);

/** @brief 转储出错现场时打印的指令字节数（dumpstack.c 中初始化为 64） */
extern uint32_t code_bytes;

/* The form of the top of the frame on the stack */
/**
 * @brief 栈帧顶部布局
 *
 * @details x86_64 使用帧指针时，每个栈帧顶部依次保存调用者栈帧地址和
 *          返回地址，沿 next_frame 即可回溯调用链。
 */
struct stack_frame {
    struct stack_frame *next_frame;   /**< 调用者栈帧的地址 */
    uint64_t            return_address; /**< 返回到调用者的指令地址 */
};

/**
 * @brief 获取调用者栈帧的帧指针
 *
 * @return 返回当前帧 next_frame 指向的调用者栈帧地址
 *
 * @details 先经 get_bp 取当前帧指针，再沿帧指针链回退一帧。
 */
static inline uint64_t caller_frame_pointer(void)
{
    struct stack_frame *frame;

    get_bp(frame);

    frame = frame->next_frame;

    return (uint64_t)frame;
}

#endif /* _ASM_X86_STACKTRACE_H */
