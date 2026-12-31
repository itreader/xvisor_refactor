/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file arch_sections.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 访问 VMM 各链接节的接口
 *
 * @details 链接脚本以 `_xxx_start` / `_xxx_end` 符号标识各节的边界，
 * 本文件将这些符号封装为可查询起始地址和大小的函数。
 */
#ifndef _ARCH_SECTIONS_H__
#define _ARCH_SECTIONS_H__

#include <vmm_types.h>

/** @name 代码段（整体）
 * @{
 */
/**
 * @brief 获取代码段的虚拟起始地址
 *
 * @return 代码段（_code_start 符号）的虚拟地址
 */
virtual_addr_t  arch_code_vaddr_start(void);
/**
 * @brief 获取代码段的物理起始地址
 *
 * @return 代码段被加载到的物理地址（由启动时记录的 _load_start 给出）
 */
physical_addr_t arch_code_paddr_start(void);
/**
 * @brief 获取代码段的大小
 *
 * @return 代码段占用字节数（_code_end 与 _code_start 之差）
 */
virtual_size_t  arch_code_size(void);
/** @} */

/** @name 模块表（module table）
 * @{
 */
extern uint8_t _modtable_start; /**< 模块表起始符号（由链接脚本定义） */
extern uint8_t _modtable_end;   /**< 模块表结束符号（由链接脚本定义） */

/**
 * @brief 获取模块表的虚拟起始地址
 *
 * @return 模块表虚拟地址
 */
static inline virtual_addr_t arch_modtable_vaddr(void)
{
    return (virtual_addr_t)&_modtable_start;
}

/**
 * @brief 获取模块表的大小
 *
 * @return 模块表字节数
 */
static inline virtual_size_t arch_modtable_size(void)
{
    return (virtual_size_t)(&_modtable_end - &_modtable_start);
}

/** @} */

/** @name PerCPU 节（每个 CPU 一份的数据）
 * @{
 */
extern uint8_t _per_cpu_start; /**< PerCPU 节起始符号（由链接脚本定义） */
extern uint8_t _per_cpu_end;   /**< PerCPU 节结束符号（由链接脚本定义） */

/**
 * @brief 获取 PerCPU 节的虚拟起始地址
 *
 * @return PerCPU 节虚拟地址
 */
static inline virtual_addr_t arch_per_cpu_vaddr(void)
{
    return (virtual_addr_t)&_per_cpu_start;
}

/**
 * @brief 获取 PerCPU 节的大小
 *
 * @return PerCPU 节字节数
 */
static inline virtual_size_t arch_per_cpu_size(void)
{
    return (virtual_size_t)(&_per_cpu_end - &_per_cpu_start);
}

/** @} */

/** @name 初始化节（init section，初始化完成后可释放）
 * @{
 */
extern uint8_t _init_start; /**< 初始化节起始符号（由链接脚本定义） */
extern uint8_t _init_end;   /**< 初始化节结束符号（由链接脚本定义） */

/**
 * @brief 获取初始化节的虚拟起始地址
 *
 * @return 初始化节虚拟地址
 */
static inline virtual_addr_t arch_init_vaddr(void)
{
    return (virtual_addr_t)&_init_start;
}

/**
 * @brief 获取初始化节的大小
 *
 * @return 初始化节字节数
 */
static inline virtual_size_t arch_init_size(void)
{
    return (virtual_size_t)(&_init_end - &_init_start);
}

/** @} */

/** @name 设备树节点 ID 表（nodeid table）
 * @{
 */
extern uint8_t _nidtable_start; /**< 节点 ID 表起始符号（由链接脚本定义） */
extern uint8_t _nidtable_end;   /**< 节点 ID 表结束符号（由链接脚本定义） */

/**
 * @brief 获取设备树节点 ID 表的虚拟起始地址
 *
 * @return 节点 ID 表虚拟地址
 */
static inline virtual_addr_t arch_nidtable_vaddr(void)
{
    return (virtual_addr_t)&_nidtable_start;
}

/**
 * @brief 获取设备树节点 ID 表的大小
 *
 * @return 节点 ID 表字节数
 */
static inline virtual_size_t arch_nidtable_size(void)
{
    return (virtual_size_t)(&_nidtable_end - &_nidtable_start);
}

/** @} */

#endif
