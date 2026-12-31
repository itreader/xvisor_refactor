/**
 * Copyright (c) 2015 Himanshu Chauhan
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
 * @file vmm_exception_table.h
 * @author Himanshu Chauhan (hchauhan@xvisor-x86.org)
 * @brief 内核异常表（Exception Table）接口
 *
 * @details 异常表由若干“允许出错的指令地址 + 修复代码地址”二元组构成。
 *          指令触发异常时，异常处理代码可通过本接口查找对应表项并跳转到
 *          修复地址继续执行。仅在架构定义 ARCH_HAS_EXCEPTION_TABLE 时
 *          维护异常表，否则搜索始终返回 NULL、初始化不执行任何操作。
 */
#ifndef __VMM_ERR_XCEPTION_TABLE_H
#define __VMM_ERR_XCEPTION_TABLE_H

/*
 * 异常表由成对的地址组成：第一项是允许触发异常的指令地址，第二项是
 * 异常发生后程序应继续执行的地址。查表过程不会修改任何寄存器，
 * 因此后续如何处理完全由修复代码决定。
 *
 * 异常表使用的修复代码与主指令路径分开存放：一切正常时无需跳过它们，
 * 它们也不会占用缓存或 TLB 表项。
 */

/**
 * @brief 异常表条目
 *
 * 每个条目描述一条允许出错的指令及其修复代码入口。
 */
struct vmm_exception_table_entry {
    uint64_t insn;  /**< 允许触发异常的指令地址 */
    uint64_t fixup; /**< 异常发生后应继续执行的修复代码地址 */
};

/**
 * @brief 在内核异常表中查找指令地址对应的条目
 *
 * @param addr 触发异常的指令地址
 * @return 找到时返回对应表项指针；未找到或未启用异常表时返回 NULL
 *
 * @note 使用二分查找，要求异常表已由 vmm_exception_table_init() 排序
 */
const struct vmm_exception_table_entry *vmm_exception_table_search(uint64_t addr);

/**
 * @brief 初始化内核异常表
 *
 * @return 始终返回 VMM_OK
 *
 * @details 对架构提供的内置异常表按指令地址升序排序，以保证二分查找的
 *          正确性；未定义 ARCH_HAS_EXCEPTION_TABLE 时为空实现。
 */
int vmm_exception_table_init(void);

#endif /* __VMM_ERR_XCEPTION_TABLE_H */
