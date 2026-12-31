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
 * @file arch_elf.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 体系结构相关的 ELF 处理例程
 */
#ifndef _ARCH_ELF_H__
#define _ARCH_ELF_H__

#include <vmm_types.h>

/* RISC-V ELF 相关的声明 */

struct vmm_module;
typedef struct vmm_module vmm_module_t;

#ifdef CONFIG_64BIT
struct elf64_hdr;
struct elf64_shdr;

/**
 * @brief 校验 ELF64 文件头是否与当前体系结构兼容
 *
 * @param x 待校验的 ELF64 文件头
 * @return 兼容返回 0，不兼容返回负值错误码
 */
int arch_elf_check_hdr(const struct elf64_hdr *x);

/**
 * @brief 对可加载模块应用 ELF64 重定位（非累加型重定位表）
 *
 * @param sechdrs 模块的节头表
 * @param strtab 字符串表
 * @param symindex 符号表在节头表中的索引
 * @param relindex 重定位节在节头表中的索引
 * @param mod 待重定位的模块
 * @return 成功返回 0，失败返回负值错误码
 */
int arch_elf_apply_relocate(struct elf64_shdr *sechdrs, const char *strtab, uint32_t symindex, uint32_t relindex, vmm_module_t *mod);

/**
 * @brief 对可加载模块应用 ELF64 累加型重定位（RELA 重定位表）
 *
 * @param sechdrs 模块的节头表
 * @param strtab 字符串表
 * @param symindex 符号表在节头表中的索引
 * @param relsec 重定位节在节头表中的索引
 * @param mod 待重定位的模块
 * @return 成功返回 0，失败返回负值错误码
 */
int arch_elf_apply_relocate_add(struct elf64_shdr *sechdrs, const char *strtab, uint32_t symindex, uint32_t relsec, vmm_module_t *mod);

#else
struct elf32_hdr;
struct elf32_shdr;

/**
 * @brief 校验 ELF32 文件头是否与当前体系结构兼容
 *
 * @param x 待校验的 ELF32 文件头
 * @return 兼容返回 0，不兼容返回负值错误码
 */
int arch_elf_check_hdr(const struct elf32_hdr *x);

/**
 * @brief 对可加载模块应用 ELF32 重定位（非累加型重定位表）
 *
 * @param sechdrs 模块的节头表
 * @param strtab 字符串表
 * @param symindex 符号表在节头表中的索引
 * @param relindex 重定位节在节头表中的索引
 * @param mod 待重定位的模块
 * @return 成功返回 0，失败返回负值错误码
 */
int arch_elf_apply_relocate(struct elf32_shdr *sechdrs, const char *strtab, uint32_t symindex, uint32_t relindex, vmm_module_t *mod);

/**
 * @brief 对可加载模块应用 ELF32 累加型重定位（RELA 重定位表）
 *
 * @param sechdrs 模块的节头表
 * @param strtab 字符串表
 * @param symindex 符号表在节头表中的索引
 * @param relsec 重定位节在节头表中的索引
 * @param mod 待重定位的模块
 * @return 成功返回 0，失败返回负值错误码
 */
int arch_elf_apply_relocate_add(struct elf32_shdr *sechdrs, const char *strtab, uint32_t symindex, uint32_t relsec, vmm_module_t *mod);

#endif

#endif
