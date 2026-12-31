/**
 * Copyright (c) 2015 Himanshu Chauhan.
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
 * @file cpu_exception_tables.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief VMM exception fixup handler.
 */

#include <cpu_exception_tables.h>

/**
 * @brief 计算异常表条目中触发异常指令的绝对地址
 *
 * @details 表项以相对偏移记录指令地址，这里将偏移叠加到字段自身地址
 *          上还原出真实指令地址。
 *
 * @param x 指向异常表条目的指针
 * @return 指令的绝对地址
 */
static inline uint64_t ex_insn_addr(const struct vmm_exception_table_entry *x)
{
    return (uint64_t)&x->insn + x->insn;
}

/**
 * @brief 计算异常表条目中修复例程的绝对地址
 *
 * @details 与 ex_insn_addr 同理，将相对 fixup 字段的偏移叠加到
 *          字段自身地址上得到修复例程地址。
 *
 * @param x 指向异常表条目的指针
 * @return 修复例程的绝对地址
 */
static inline uint64_t ex_fixup_addr(const struct vmm_exception_table_entry *x)
{
    return (uint64_t)&x->fixup + x->fixup;
}

/**
 * @brief 根据当前寄存器 PC 在异常表中查找并应用修复
 *
 * @details 以 regs->rip 在异常表中搜索条目，命中时将其 rip 改写为
 *          条目的 fixup 值；未命中则保持原样。
 *
 * @param regs 发生异常时保存的 CPU 寄存器上下文
 * @return 完成修复返回 1，未找到修复项返回 0
 */
int fixup_exception(struct arch_regs *regs)
{
    const struct vmm_exception_table_entry *fixup;
    // uint64_t new_ip;

    fixup = vmm_exception_table_search(regs->rip);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
if (fixup) {
        // new_ip = ex_fixup_addr(fixup);
        regs->rip = fixup->fixup;  // new_ip;

        return 1;
    }

    return 0;
}
