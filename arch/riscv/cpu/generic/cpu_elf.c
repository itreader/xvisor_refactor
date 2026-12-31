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
 * @file cpu_elf.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V 架构相关的 ELF 模块加载支持
 *
 * @details 提供模块 ELF 头检查和重定位处理接口。当前 RISC-V 平台
 *          尚未实现重定位，加载可重定位模块时会给出错误提示。
 */

#include <libs/elf.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/**
 * @brief 检查 RISC-V ELF 模块头部是否合法
 *
 * @param x 指向 ELF 头部的指针（当前未使用）
 * @return 恒返回 0，表示不做额外限制
 */
#ifdef CONFIG_64BIT
int arch_elf_check_hdr(const struct elf64_hdr *x)
#else

/**
 * @brief 检查 32 位 RISC-V ELF 模块头部是否合法
 *
 * @param[in] x 指向 ELF32 头部的指针（当前未使用）
 *
 * @return 恒返回 0，表示不做任何额外限制
 */
int arch_elf_check_hdr(const struct elf32_hdr *x)
#endif
{
    /* TODO: 尚未实现架构相关的 ELF 头检查。 */
    return 0;
}

/**
 * @brief 应用 RISC-V ELF 模块的普通重定位
 *
 * @param sechdrs 节头表
 * @param strtab 字符串表
 * @param symindex 符号表节索引
 * @param relindex 重定位节索引
 * @param mod 目标模块
 * @return 当前实现不支持重定位，恒返回 0
 */
#ifdef CONFIG_64BIT
int arch_elf_apply_relocate(
    struct elf64_shdr *sechdrs,
#else
int arch_elf_apply_relocate(
    struct elf32_shdr *sechdrs,
#endif
    const char *strtab, uint32_t symindex, uint32_t relindex, vmm_module_t *mod)
{
    /* TODO: RISC-V 平台暂不支持普通重定位。 */
    vmm_printf("module %s: RELOCATION unsupported\n", mod->name);
    return 0;
}

/**
 * @brief 应用 RISC-V ELF 模块的附加重定位
 *
 * @param sechdrs 节头表
 * @param strtab 字符串表
 * @param symindex 符号表节索引
 * @param relsec 附加重定位节索引
 * @param mod 目标模块
 * @return 当前实现不支持附加重定位，恒返回 VMM_ERR_NOEXEC
 */
#/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
ifdef CONFIG_64BIT
int arch_elf_apply_relocate_add(
    struct elf64_shdr *sechdrs,
#else
int arch_elf_apply_relocate_add(
    struct elf32_shdr *sechdrs,
#endif
    const char *strtab, uint32_t symindex, uint32_t relsec, vmm_module_t *mod)
{
    /* TODO: RISC-V 平台暂不支持附加重定位。 */
    vmm_printf("module %s: ADD RELOCATION unsupported\n", mod->name);
    return VMM_ERR_NOEXEC;
}
