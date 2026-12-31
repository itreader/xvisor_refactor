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
 * @file cpu_elf.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief implementation of CPU specific elf functions
 */

#include <libs/elf.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/**
 * @brief 检查 AARCH64 ELF 模块头部是否合法
 *
 * @param x 指向 ELF64 头部的指针
 *
 * @return 合法返回 1；非 AARCH64 可执行文件、入口地址未 4 字节对齐
 *         或 ABI 未知时返回 0
 *
 * @details ABI 检查沿用 ARM32 的 EF_ARM_EABI_MASK/EF_ARM_EABI_UNKNOWN
 *          掩码位。
 */
int arch_elf_check_hdr(const struct elf64_hdr *x)
{
    /* Make sure it's an AARCH64 executable */
    if (x->e_machine != EM_AARCH64) {
        return 0;
    }

    /* Make sure the entry address is reasonable */
    if (x->e_entry & 3) {
        return 0;
    }

    /* Don't allow unknown ABI */
    if ((x->e_flags & EF_ARM_EABI_MASK) == EF_ARM_EABI_UNKNOWN) {
        return 0;
    }

    return 1;
}

/**
 * @brief 应用 AARCH64 ELF 模块的普通重定位
 *
 * @param sechdrs 节头表（未使用）
 * @param strtab 符号字符串表（未使用）
 * @param symindex 符号表节索引（未使用）
 * @param relindex 重定位节索引（未使用）
 * @param mod 目标模块（用于打印错误信息）
 *
 * @return 当前实现不支持重定位，仅打印提示后返回 0
 */
int arch_elf_apply_relocate(struct elf64_shdr *sechdrs, const char *strtab, uint32_t symindex, uint32_t relindex, vmm_module_t *mod)
{
    vmm_printf("module %s: RELOCATION unsupported\n", mod->name);
    return 0;
}

/**
 * @brief 应用 AARCH64 ELF 模块的附加（ RELA 型）重定位
 *
 * @param sechdrs 节头表（未使用）
 * @param strtab 符号字符串表（未使用）
 * @param symindex 符号表节索引（未使用）
 * @param relsec 附加重定位节索引（未使用）
 * @param mod 目标模块（用于打印错误信息）
 *
 * @return 恒返回 VMM_ERR_NOEXEC
 *
 * @details arm64 平台不支持 RELA 型附加重定位，仅打印提示。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int arch_elf_apply_relocate_add(struct elf64_shdr *sechdrs, const char *strtab, uint32_t symindex, uint32_t relsec, vmm_module_t *mod)
{
    vmm_printf("module %s: ADD RELOCATION unsupported\n", mod->name);
    return VMM_ERR_NOEXEC;
}
