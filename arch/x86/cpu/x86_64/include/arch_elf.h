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
 * @file arch_elf.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief arch specific ELF routines
 */
#ifndef _ARCH_ELF_H__
#define _ARCH_ELF_H__

#include <vmm_types.h>

/*
 * These are used to set parameters in the core dumps.
 */
#define ELF_CLASS ELFCLASS64
#define ELF_DATA  ELFDATA2LSB
#define ELF_ARCH  EM_X86_64

struct vmm_module;
typedef struct vmm_module vmm_module_t;

struct elf64_hdr;
struct elf64_shdr;

/**
 * @brief 校验 ELF 文件头是否符合 x86_64 架构要求
 *
 * 供模块加载时确认镜像的机器类型、字宽等与当前架构匹配。
 * x86_64 当前实现为占位版本，尚未做实际校验。
 *
 * @param x 待校验的 64 位 ELF 文件头
 * @return 非 0 表示文件头合法，0 表示非法；当前实现固定返回 0
 */
int arch_elf_check_hdr(const struct elf64_hdr *x);

/**
 * @brief 处理模块的 SHT_REL 类型重定位段
 *
 * 遍历重定位段中的每条 Elf64_Rela 记录，按符号表解析符号地址后
 * 将重定位项写入模块对应的目标段。x86_64 当前实现为占位版本。
 *
 * @param sechdrs 模块 ELF 的节头数组，用于定位重定位段与目标段
 * @param strtab 节名称字符串表，用于打印错误信息中的段名
 * @param symindex 符号表所在节的索引
 * @param relindex 待处理重定位段（SHT_REL）在节头数组中的索引
 * @param mod 正在加载的模块对象，提供符号地址与内核符号查找上下文
 * @return 成功返回 0；失败返回负错误码；当前实现固定返回 VMM_ERR_NOEXEC
 */
int arch_elf_apply_relocate(struct elf64_shdr *sechdrs, const char *strtab, uint32_t symindex, uint32_t relindex, vmm_module_t *mod);

/**
 * @brief 处理模块的 SHT_RELA 类型重定位段
 *
 * 与 arch_elf_apply_relocate() 类似，但重定位记录带显式加数（addend），
 * 写入目标位置时需将符号值加上加数。x86_64 当前实现为占位版本。
 *
 * @param sechdrs 模块 ELF 的节头数组，用于定位重定位段与目标段
 * @param strtab 节名称字符串表，用于打印错误信息中的段名
 * @param symindex 符号表所在节的索引
 * @param relsec 待处理重定位段（SHT_RELA）在节头数组中的索引
 * @param mod 正在加载的模块对象，提供符号地址与内核符号查找上下文
 * @return 成功返回 0；失败返回负错误码；当前实现固定返回 VMM_ERR_NOEXEC
 */
int arch_elf_apply_relocate_add(struct elf64_shdr *sechdrs, const char *strtab, uint32_t symindex, uint32_t relsec, vmm_module_t *mod);

#endif
