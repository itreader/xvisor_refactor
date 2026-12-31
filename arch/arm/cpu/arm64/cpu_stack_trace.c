/**
 * Copyright (c) 2013 Sukanto Ghosh.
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
 * @brief ARM64 specific function stack_trace.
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

/*
 * AArch64 PCS assigns the frame pointer to x29.
 *
 * A simple function prologue looks like this:
 *      sub     sp, sp, #0x10
 *      stp     x29, x30, [sp]
 *      mov     x29, sp
 *
 * A simple function epilogue looks like this:
 *      mov     sp, x29
 *      ldp     x29, x30, [sp]
 *      add     sp, sp, #0x10
 */
/**
 * @brief 依据帧指针栈布局向上回溯一层，把 frame 更新为调用者帧
 *
 * @param frame 输入/输出参数，当前栈帧描述；回溯成功时被改写为上一层帧的 sp/fp/pc
 * @return 回溯成功返回 0；帧指针非法（fp 小于当前 sp）无法继续时返回 -1
 */
int unwind_frame(struct stackframe *frame)
{
    uint64_t low;
    uint64_t fp = frame->fp;

    low         = frame->sp;

    // if (fp < low ||  fp & 0xf)
    if (fp < low) {
        return -1;
    }

    frame->sp = fp + 0x10;
    frame->fp = *(uint64_t *)(fp);
    frame->pc = *(uint64_t *)(fp + 8);

    return 0;
}

/**
 * @brief 自当前栈帧起逐层回溯，对每一帧调用回调直至回调要求停止或回溯失败
 *
 * @param frame 起始栈帧描述，回溯过程中被逐层改写
 * @param fn 每帧回调函数，收到当前帧与 data；返回非 0 时立即停止遍历
 * @param data 传给回调 fn 的不透明上下文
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
 * @brief 栈帧回调：把当前帧的 PC 记录进栈回溯结果，可跳过前若干帧
 *
 * @param frame 当前栈帧描述，其 pc 字段被记录
 * @param d 指向 struct stack_trace_data 的上下文，含目标 trace 与待跳过帧数 skip
 * @return 需继续遍历返回 0；结果条目已满（nr_entries 达到 max_entries）返回非 0 以停止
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
 * @brief 采集当前 CPU 的调用栈回溯，按 trace->skip 跳过前若干帧后填入 trace->entries
 *
 * @param trace 输出参数，接收回溯结果的栈回溯结构（含跳过帧数、条目数组与容量）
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
