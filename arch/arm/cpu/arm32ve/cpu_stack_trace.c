/**
 * Copyright (c) 2012 Sukanto Ghosh.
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
 * @file cpu_stack_trace.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief ARM32 specific function stack_trace.
 *
 * Portions of this file are derived from arch/arm/kernel/stack_trace.c
 * in linux source
 *
 */

#include <libs/kallsyms.h>
#include <libs/stack_trace.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_stdio.h>

struct stackframe {
    uint64_t fp;
    uint64_t sp;
    uint64_t lr;
    uint64_t pc;
};

#define ALIGN(x, a) (((x) + (a) - 1) & ~((a) - 1))

/*
 * Unwind the current stack frame and store the new register values in the
 * structure passed as argument. Unwinding is equivalent to a function return,
 * hence the new PC value rather than LR should be used for backtrace.
 *
 * With framepointer enabled, a simple function prologue looks like this:
 *  mov ip, sp
 *  stmdb   sp!, {fp, ip, lr, pc}
 *  sub fp, ip, #4
 *
 * A simple function epilogue looks like this:
 *  ldm sp, {fp, sp, pc}
 *
 * Note that with framepointer enabled, even the leaf functions have the same
 * prologue and epilogue, therefore we can ignore the LR value in this case.
 */
/**
 * @brief 沿帧指针链回退一帧
 *
 * @param frame 栈帧描述，输入当前帧，输出上一帧的 fp/sp/pc
 * @return 成功返回 0；帧指针越界（不在 [sp+12, 按 4096 对齐的上界) 内）时
 *         返回 VMM_ERR_FAIL
 */
int unwind_frame(struct stackframe *frame)
{
    uint64_t high, low;
    uint64_t fp = frame->fp;

    /* only go to a higher address on the stack */
    low         = frame->sp;
    high        = ALIGN(low, 4096);

    /* check current frame pointer is within bounds */
    if (fp < (low + 12) || fp + 4 >= high) {
        return VMM_ERR_FAIL;
    }

    /* restore the registers from the stack frame */
    frame->fp = *(uint64_t *)(fp - 12);
    frame->sp = *(uint64_t *)(fp - 8);
    frame->pc = *(uint64_t *)(fp - 4);

    return 0;
}

/**
 * @brief 遍历栈帧并对每一帧调用回调
 *
 * @param frame 初始栈帧描述
 * @param fn 帧处理回调，返回非 0 时停止遍历
 * @param data 传递给回调的私有数据
 *
 * @details 只要回调未要求停止且帧回退成功，就继续向上一帧回溯。
 */
void walk_stackframe(struct stackframe *frame, int (*fn)(struct stackframe *, void *), void *data)
{
    for (;;) {
        int ret;

        if (fn(frame, data)) {
            break;
        }

        ret = unwind_frame(frame);

        if (ret < 0) {
            break;
        }
    }
}

struct stack_trace_data {
    struct stack_trace *trace;
    uint32_t            skip;
};

/**
 * @brief 栈帧遍历回调：把当前帧 PC 保存到 stack_trace 中
 *
 * @param frame 当前栈帧
 * @param d 指向 struct stack_trace_data 的上下文
 * @return 已收集足够帧时返回非 0 以停止遍历，否则返回 0
 *
 * @details ARM32 回溯直接使用帧中保存的 PC 作为调用点地址；
 *          先跳过指定数量的帧后再记录。
 */
static int save_trace(struct stackframe *frame, void *d)
{
    struct stack_trace_data *data  = d;
    struct stack_trace      *trace = data->trace;
    uint64_t                 addr  = frame->pc;

    if (data->skip) {
        data->skip--;
        return 0;
    }

    trace->entries[trace->nr_entries++] = addr;

    return trace->nr_entries >= trace->max_entries;
}

/**
 * @brief 保存当前调用栈的栈回溯信息
 *
 * @param trace 输出栈回溯结构
 *
 * @details 以当前栈指针、帧地址、返回地址和本函数地址初始化起始帧，
 *          然后遍历栈帧并记录各帧 PC。
 */
void arch_save_stack_trace(struct stack_trace *trace)
{
    struct stack_trace_data data;
    struct stackframe       frame;

    data.trace = trace;
    data.skip  = trace->skip;

    register uint64_t current_sp asm("sp");

    frame.fp = (uint64_t)__builtin_frame_address(0);
    frame.sp = current_sp;
    frame.lr = (uint64_t)__builtin_return_address(0);
    frame.pc = (uint64_t)arch_save_stack_trace;

    walk_stackframe(&frame, save_trace, &data);
}
