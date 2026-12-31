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
 * @file cpu_exception_tables.h
 * @author Himanshu Chauhan (hchauhan@xvisor-x86.org)
 * @brief Exception fixup related header file.
 */

#ifndef __CPU_EXCEPTION_TABLES_H
#define __CPU_EXCEPTION_TABLES_H

#include <arch_regs.h>
#include <vmm_exception_table.h>

/**
 * @brief 在异常表中查找出错指令对应的修复项并改写 RIP（异常修复）
 *
 * @param[in,out] regs 异常发生时的 CPU 寄存器现场；命中修复表时其 rip
 *                     被改写为对应异常表项的 fixup 地址
 * @return 找到修复项并完成修复返回 1；异常表中无匹配项返回 0
 */
extern int fixup_exception(struct arch_regs *regs);

#endif /* __CPU_EXCEPTION_TABLES_H */
