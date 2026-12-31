/**
 * Copyright (c) 2018 Anup Patel.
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
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V 栈回溯实现
 *
 * @details 基于帧指针链进行栈回溯：帧指针（s0/fp）指向上一帧保存的
 *          {fp, ra} 结构，逐帧读取返回地址并保存到 stack_trace 中。
 */

#include <libs/kallsyms.h>
#include <libs/stack_trace.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_macros.h>
#include <vmm_stdio.h>

/** @brief 帧指针链中的一帧：保存上一帧指针和返回地址 */
struct stackframe_ll {
    uint64_t fp; /**< 上一帧的帧指针 */
    uint64_t ra; /**< 当前帧的返回地址 */
};

/** @brief 栈回溯过程中使用的栈帧描述 */
struct stackframe {
    uint64_t             sp; /**< 当前栈指针 */
    struct stackframe_ll ll; /**< 当前帧的帧指针链信息 */
};

/**
 * @brief 沿帧指针链回退一帧
 *
 * @param frame 栈帧描述，输入当前帧，输出上一帧
 * @return 成功返回 0，帧指针非法时返回 -1
 *
 * @details 帧指针必须位于 [sp + sizeof(struct stackframe_ll),
 *          按 4KB 向上取整) 范围内且 8 字节对齐；合法的帧指针
 *          减一得到上一帧保存的 {fp, ra} 结构。
 */
int unwind_frame(struct stackframe *frame)
{
    uint64_t              low, high;
    uint64_t              fp = frame->ll.fp;
    struct stackframe_ll *ll;

    /* 校验帧指针的合法范围和对齐 */
    low  = frame->sp + sizeof(struct stackframe_ll);
    high = roundup2_order_size(frame->sp, 12);

    if (unlikely(fp < low || fp > high || fp & 0x7)) {
        return -1;
    }

    ll           = (struct stackframe_ll *)fp - 1;
    frame->ll.fp = ll->fp;
    frame->ll.ra = ll->ra;
    frame->sp    = fp;

    return 0;
}

/**
 * @brief 遍历栈帧并对每一帧调用回调
 *
 * @param frame 初始栈帧描述
 * @param fn 帧处理回调，返回非 0 时停止遍历
 * @param data 传递给回调的私有数据
 *
 * @details 只要回调未要求停止且帧指针仍然合法，就继续向上一帧回溯。
 */
void walk_stackframe(struct stackframe *frame, int (*fn)(struct stackframe *, void *), void *data)
{
    for (;;) {
        int ret;

        if (fn(frame, data) != 0) {
            break;
        }

        ret = unwind_frame(frame);

        if (ret < 0) {
            break;
        }
    }
}

/** @brief 保存栈回溯结果时使用的上下文 */
struct stack_trace_data {
    struct stack_trace *trace; /**< 输出栈回溯结构 */
    uint32_t            skip;  /**< 仍需跳过的帧数 */
};

/**
 * @brief 栈帧遍历回调：把返回地址保存到 stack_trace 中
 *
 * @param frame 当前栈帧
 * @param d 指向 struct stack_trace_data 的上下文
 * @return 已收集足够帧时返回非 0 以停止遍历，否则返回 0
 *
 * @details 返回地址指向调用指令的下一条指令，减 4 得到调用点地址；
 *          跳过指定数量的帧后再记录。
 */
static int save_trace(struct stackframe *frame, void *d)
{
    struct stack_trace_data *data  = d;
    struct stack_trace      *trace = data->trace;
    uint64_t                 addr  = frame->ll.ra - 0x4;

    if (data->skip != 0U) {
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
 * @details 以当前栈指针和帧地址初始化起始帧，返回地址取本函数执行
 *          后的位置，然后遍历栈帧并记录返回地址。
 */
void arch_save_stack_trace(struct stack_trace *trace)
{
    struct stack_trace_data data;
    struct stackframe       frame;

    data.trace = trace;
    data.skip  = trace->skip;

    register uint64_t current_sp asm("sp");

    frame.sp    = current_sp;
    frame.ll.fp = (uint64_t)__builtin_frame_address(0);
    frame.ll.ra = (uint64_t)arch_save_stack_trace + 0x4;

    walk_stackframe(&frame, save_trace, &data);
}
