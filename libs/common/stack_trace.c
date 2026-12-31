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
 * @file stack_trace.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief 栈回溯 (stack tracing) 库
 */

#include <libs/kallsyms.h>
#include <libs/stack_trace.h>
#include <vmm_compiler.h>
#include <vmm_stdio.h>

/**
 * @brief 采集栈回溯的弱符号默认实现 (空操作)
 *
 * @details 不采集任何栈帧, 仅用于架构未提供
 *          arch_save_stack_trace() 时保证链接通过;
 *          架构代码可用强符号定义覆盖它。
 *
 * @param[out] trace 栈回溯描述符, 本实现不会修改其内容
 */
void __weak arch_save_stack_trace(struct stack_trace *trace) {}

/**
 * @brief 打印栈回溯中记录的各个返回地址及对应符号名
 *
 * @details 对 trace->entries[] 中前 nr_entries 个地址调用
 *          kallsyms_sprint_symbol() 解析符号, 再按
 *          "0x%08lX %s" 格式输出到控制台。
 *
 * @param[in] trace 待打印的栈回溯描述符
 */

void print_stack_trace(struct stack_trace *trace)
{
    int  i;
    char symname[KSYM_NAME_LEN];

    if (WARN_ON(!trace->entries)) {
        return;
    }

    for (i = 0; i < trace->nr_entries; i++) {
        kallsyms_sprint_symbol(symname, trace->entries[i]);
        vmm_printf("0x%08lX %s\n", trace->entries[i], symname);
    }
}

/**
 * @brief 采集并打印当前调用栈的回溯信息
 *
 * @details 在栈上准备 12 项地址数组, 跳过最上面的 2 个栈帧
 *          (本函数自身及其调用者), 调用 arch_save_stack_trace()
 *          采集后交由 print_stack_trace() 输出。
 *
 * @note 仅当架构提供了 arch_save_stack_trace() 实现时才有实际输出;
 *       默认弱符号实现为空操作, 此时不会打印任何内容。
 */

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void dump_stack_trace(void)
{
    struct stack_trace trace;
    uint64_t           entries[12];

    trace.nr_entries  = 0;
    trace.max_entries = 12;
    trace.entries     = entries;
    trace.skip        = 2;

    arch_save_stack_trace(&trace);
    print_stack_trace(&trace);
}
