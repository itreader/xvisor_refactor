/**
 *  Copyright (C) 1991, 1992  Linus Torvalds
 *  Copyright (C) 2000, 2001, 2002 Andi Kleen, SuSE Labs
 *
 * @file dumpstack.c
 * @brief x86 调用栈打印与栈回溯
 *
 * @details 提供 Xvisor 在 x86 上输出调用栈所需的通用例程：逐个打印栈槽中的
 *          返回地址及其符号（print_address）、校验栈指针是否落在合法栈范围内
 *          （valid_stack_ptr）、沿帧指针链回溯调用栈（print_context_stack_bp），
 *          并以 stack_trace_ops 回调形式封装出 show_trace_log_lvl / show_trace
 *          供崩溃与告警路径打印 "Call Trace:" 列表。
 *
 *          代码段归属判定由 __x86_vmm_address()（见 arch/x86/cpu/x86_64/
 *          cpu_main.c）提供，栈遍历框架 dump_trace() 由 arch/x86/cpu/x86_64/
 *          dumpstack_64.c 提供。
 */
#include <arch_regs.h>
#include <libs/kallsyms.h>
#include <libs/stack_trace.h>
#include <stack_trace.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_stdio.h>

/**
 * @brief 判断虚拟地址是否位于 Xvisor 代码段内
 *
 * @param addr 待判断的虚拟地址
 * @return 位于代码段范围内返回 1，否则返回 0
 *
 * @note 具体实现由 cpu/x86_64/cpu_main.c 提供
 */
extern uint8_t __x86_vmm_address(virtual_addr_t addr);

/** @brief 打印栈内容时每行显示的栈槽个数 */
#define STACKSLOTS_PER_LINE 4

/** @brief 打印栈附近机器码时读取的字节数 */
uint32_t code_bytes            = 64;
/** @brief 调用栈最多回溯打印的栈槽深度（3 行） */
int      kstack_depth_to_print = 3 * STACKSLOTS_PER_LINE;

/**
 * @brief 打印调用栈中的一个返回地址及其符号名
 *
 * @param address 待打印的返回地址
 * @param reliable 地址可信标志：非 0 表示可信，为 0 时以 "? " 前缀标注
 */
void print_address(uint64_t address, int reliable)
{
    vmm_printf(" [<%p>] %s%pB\n", (void *)address, reliable ? "" : "? ", (void *)address);
}

/**
 * @brief 判断栈指针是否位于合法的栈范围内
 *
 * @details x86-64 最多可能有三类内核栈：进程栈、中断栈以及严重异常（double
 *          fault、NMI、stack fault、debug、MCE）硬件栈。当前实现不区分调用
 *          来源，仅把 (end, end + 0x2000) 视为合法区间。
 *
 * @param[in] p 待检查的栈指针
 * @param[in] size 栈槽大小（当前实现中未使用）
 * @param[in] end 栈底地址，合法范围为 (end, end + 0x2000)
 *
 * @return 位于合法范围内返回 1，否则返回 0
 *
 * @note 尚未按调用来源区分上述三类内核栈（源码原有 FIXME），属代码现状，本批仅登记不改。
 */
static inline int valid_stack_ptr(void *p, uint32_t size, void *end)
{
    void *start = (void *)((uint64_t)end + 0x2000);

    if (p > end && p < start) {
        return 1;
    }

    return 0;
}

#if 0
/**
 * @brief 沿栈增长方向扫描，逐个回调输出栈中疑似返回地址的项（暂未启用）
 *
 * @param stack 起始栈指针
 * @param bp 当前帧指针（struct stack_frame 链首）
 * @param ops 遍历过程中的输出与判定回调
 * @param data 传给回调的私有数据
 * @param end 栈底地址，供 valid_stack_ptr() 界定有效范围
 * @return 遍历结束时的帧指针
 *
 * @note 本函数被 `#if 0` 屏蔽，仅有 stack_trace.h 中的 extern 声明而没有定义；
 *       实际生效的遍历回调是下方 print_context_stack_bp()。
 */
uint64_t
print_context_stack(uint64_t *stack, uint64_t bp,
                    const struct stack_trace_ops *ops, void *data,
                    uint64_t *end)
{
    struct stack_frame *frame = (struct stack_frame *)bp;

    while (valid_stack_ptr(stack, sizeof(*stack), end)) {
        uint64_t addr;

        addr = *stack;

        if (__x86_vmm_address(addr)) {
            if ((uint64_t) stack == bp - sizeof(long)) {
                ops->address(data, addr, 1);
                frame = frame->next_frame;
                bp = (uint64_t) frame;
            } else {
                ops->address(data, addr, 0);
            }
        }

        stack++;
    }

    return bp;
}
#endif

/**
 * @brief 沿帧指针链回溯调用栈并逐个上报返回地址
 *
 * @param stack 起始栈指针（当前实现中未直接使用，回溯从 bp 指向的帧开始）
 * @param bp 当前帧的帧指针
 * @param ops 栈回溯回调集合，经 ops->address 上报每个可信返回地址
 * @param data 传递给回调的私有数据
 * @param end 栈底地址，用于限定回溯范围
 * @return 返回回溯终止时所在的栈帧地址
 *
 * @details 每帧的返回地址必须落在 Xvisor 代码段内才继续向上回溯，
 *          遇到不可信地址立即停止。
 */
uint64_t print_context_stack_bp(uint64_t *stack, uint64_t bp, const struct stack_trace_ops *ops, void *data, uint64_t *end)
{
    struct stack_frame *frame    = (struct stack_frame *)bp;
    uint64_t           *ret_addr = &frame->return_address;

    while (valid_stack_ptr(ret_addr, sizeof(*ret_addr), end)) {
        uint64_t addr = *ret_addr;

        if (!__x86_vmm_address(addr)) {
            break;
        }

        ops->address(data, addr, 1);
        frame    = frame->next_frame;
        ret_addr = &frame->return_address;
    }

    return (uint64_t)frame;
}

/**
 * @brief 栈回调：打印栈名称及其前缀
 *
 * @param data 打印时使用的前缀字符串（按 char * 解释的私有数据）
 * @param name 栈名称
 * @return 恒返回 0，表示继续栈回溯
 */
static int print_trace_stack(void *data, char *name)
{
    vmm_printf("%s <%s> ", (char *)data, name);
    return 0;
}

/**
 * @brief 地址回调：打印栈回溯中的一个返回地址
 *
 * @param data 私有数据（当前实现中未使用）
 * @param addr 待打印的返回地址
 * @param reliable 地址可信标志，透传给 print_address
 *
 * @details 每行打印一个地址/符号条目。
 */
static void print_trace_address(void *data, uint64_t addr, int reliable)
{
    // vmm_printf(data);
    print_address(addr, reliable);
}

/** @brief 打印式栈回溯的回调集合：打印栈名与返回地址，并按帧指针链遍历栈 */
static const struct stack_trace_ops print_trace_ops = {
    .stack      = print_trace_stack,
    .address    = print_trace_address,
    .walk_stack = print_context_stack_bp,
};

/**
 * @brief 打印带日志级别前缀的调用栈回溯
 *
 * @param regs 触发回溯时的寄存器上下文，透传给 dump_trace，可为 NULL
 * @param stack 起始栈指针，为 NULL 时由 dump_trace 自行推导
 * @param bp 起始帧指针，为 0 时由 dump_trace 自行获取
 * @param log_lvl 打印 "Call Trace:" 行时使用的前缀字符串
 */
void show_trace_log_lvl(struct arch_regs *regs, uint64_t *stack, uint64_t bp, char *log_lvl)
{
    vmm_printf("%sCall Trace:\n", log_lvl);
    dump_trace(regs, stack, bp, &print_trace_ops, log_lvl);
}

/**
 * @brief 打印调用栈回溯（不带日志级别前缀）
 *
 * @param regs 触发回溯时的寄存器上下文，可为 NULL
 * @param stack 起始栈指针，可为 NULL
 * @param bp 起始帧指针，为 0 时自动获取
 */
void show_trace(struct arch_regs *regs, uint64_t *stack, uint64_t bp)
{
    show_trace_log_lvl(regs, stack, bp, "");
}

#if 0
/**
 * @brief 打印指定栈指针处的栈内容与调用轨迹（暂未启用）
 *
 * @param regs 寄存器上下文，用于推导起始帧指针
 * @param sp 起始栈指针
 *
 * @note 本函数被 `#if 0` 屏蔽；其中 stack_frame() 只接受一个参数
 *       （见 stack_trace.h），故若重新启用需先修正调用形式。
 */
void show_stack(struct arch_regs *regs, uint64_t *sp)
{
    uint64_t bp = 0;

    bp = stack_frame(NULL, regs);
    show_stack_log_lvl(NULL, sp, bp, "");
}
#endif
